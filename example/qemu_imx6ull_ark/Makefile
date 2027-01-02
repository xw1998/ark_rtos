# Ark RTOS —— QEMU mcimx6ul-evk（Cortex-A7）内核 bring-up 构建
#
# 用法（在仓库根目录执行）：
#   make -f example/qemu_imx6ull_ark/Makefile          # 构建 build/qemu_imx6ull_ark/ark_imx6ull.elf
#   make -f example/qemu_imx6ull_ark/Makefile run      # 构建并在 QEMU 上跑（串口落 build/.../out.txt）
#   make -f example/qemu_imx6ull_ark/Makefile PRIV=1 BUILD=build/qemu_imx6ull_ark_priv
#                                                     # 同上，但任务跑 User 模式（ARKRTOS_USE_PRIV=1）
#
# 约束：工具链没有 libc，全程 -nostdlib；只链接 -lgcc（整数除法等助手）。
# 浮点：-mfloat-abi=soft，与板级 ARKRTOS_USE_FPU = 0 一致。
#
# 复用 example/qemu_mps2_an386/{libc_shim.c,kernel_stubs.c}：两份 shim 与板
# 无关（前者是字符串/内存函数替代，后者是「本档明确不支持」的失败桩），
# 复制第三份只会让「改了其中一份」变成三处对齐的老问题。

TOOLCHAIN ?= D:/AItools/msys2/msys64/ucrt64/bin
CROSS     ?= arm-none-eabi-
EXT       ?= .exe
CC        := $(TOOLCHAIN)/$(CROSS)gcc$(EXT)
OBJCOPY   := $(TOOLCHAIN)/$(CROSS)objcopy$(EXT)
OBJDUMP   := $(TOOLCHAIN)/$(CROSS)objdump$(EXT)
SIZE      := $(TOOLCHAIN)/$(CROSS)size$(EXT)

QEMU      ?= D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe

# cortex-a7 + ARM 状态（A-profile；不是 thumb 不是 mthumb）
ARCH_FLAGS := -mcpu=cortex-a7 -marm -mfloat-abi=soft

# BUILD / PRIV 都可从命令行覆盖：
#   make -f example/qemu_imx6ull_ark/Makefile PRIV=1 BUILD=build/qemu_imx6ull_ark_priv
# PRIV=1 打开 ARKRTOS_USE_PRIV（任务跑 User 模式），默认 0 = 任务跑 SVC，
# 两档产物必须分目录，否则 .cflags.stamp 之外的中间物会互相覆盖。
BUILD ?= build/qemu_imx6ull_ark
PRIV  ?= 0
# PRIV=1 的档位同时打开「用户态故障回收」（User 上下文里的 UNDEF/ABT 重启任务
# 而不是停机）。它默认是 0（features.h），这里只做「用户态档 = 全开」的成对
# 口径，这样门禁第二档测的就是完整的用户态语义。
UFAULT ?= $(PRIV)
# MMU=1 打开「按任务页表」（用户任务只看得见自己那一页），默认跟 PRIV 一起开：
# 用户态档测的就是完整隔离语义。PRIV=0 时无意义（没有非特权态），保持 0。
MMU   ?= $(PRIV)
# FPU=1 打开「VFP/NEON 现场保存」（任务切换时存/装 s0-s31 + FPSCR），默认跟
# PRIV 一起开。它同时把 -mfpu=vfpv4 交给汇编器与编译器：**不改浮点 ABI**
# （-mfloat-abi=soft 保持），只是让 .S 里的 vstmia/vldmia/vmsr 与 C 内联汇编
# 能被汇编，编译器仍不生成 VFP 代码 —— 浮点只从手写夹具进去。
FPU   ?= $(PRIV)
ifeq ($(FPU),1)
ARCH_FLAGS += -mfpu=vfpv4
endif
# PAGING=1 打开「每空间页表 + 帧池」这一档（kernelsrc/port/arm/cortex-a7/
# arkrtos_a7_paging.c）。它与 MMU=1（按任务页表）互斥：两者都靠 TTBR0 切表，
# 同时开会互相拆台，所以这里强制 MMU=0，paging.c 里另有一条 #error 兜底。
PAGING ?= 0
ifeq ($(PAGING),1)
MMU := 0
endif
# LX=1 打开「Linux 可执行文件」档：ELF 装载器 + Linux 系统调用 ABI +
# VFS/ramfs（程序按路径读，装载路径与 LA64 完全同一条）。它要求 PAGING=1：
# 可执行窗口 VA=0x40000000 在 i.MX6UL 上没有物理内存，只有分页后端能把
# 它映到帧池；无分页档写窗口就是写空洞（数据中止）。三处开关跟着 LX 走，
# 单独打开其中任意一个都是半档，不给这种组合。
LX ?= 0
ifeq ($(LX),1)
BLK := 1
VFS := 1
EXITCODE := 1
ifeq ($(PAGING),1)
else
$(error LX=1 requires PAGING=1: the ELF window VA 0x40000000 is only mapped by the paging backend)
endif
else
BLK := 0
VFS := 0
EXITCODE := 0
endif
# LDRV=1 打开「Linux 驱动源码级移植」层（kernelsrc/linuxshim/include/linux/
# + kernelsrc/src/arkrtos_ldrv.c 通用层 + board/imx6ull_100ask/drvgpio_mxc.c 芯片驱动）：
# 驱动按 Linux 的写法编进内核；芯片驱动**只在板级目录**，内核核心不含芯片名。
# 它与其他档正交——不看 PRIV/MMU/PAGING，MCU 档（PRIV=0 无 MMU）也能开，
# 因为这一层只用静态 C 表当设备树、只用 readl/writel 碰寄存器。默认关：
# 关档两份实现都是空 TU，镜像逐字节不变。
LDRV  ?= 0

# 内核中断核心（ARKRTOS_USE_IRQ）：控制器表 + 线号账本 + 分发入口。
# 默认 0（关档编成空 TU，port 维持静态分发，镜像逐字节不变）。
# LDRV=1 时强制打开：shim 的 request_irq 就挂在这本账上，没有账本它只能
# 返回 -ENOSYS —— 那是「接口在、语义不在」，不算实现（arkrtos_config.h
# 里也有 #error 兜住，这里先算好，免得用户还要多敲一个 -D）。
IRQ   ?= 0
ifeq ($(LDRV),1)
IRQ   := 1
endif
# LDRVFS=1 把驱动 shim 的两张登记表（sysfs 属性 / debugfs 值）挂成 /sys：
#   /sys/devices/<dev>/<attr>、/sys/kernel/debug/<key>
# 它是 VFS 里的一个 fsdrv（kernelsrc/components/ark_vfs/port/ark_vfs_ldrvfs.c），
# 所以要 VFS=1；表的来源在内核核心，所以要 LDRV=1。默认 0：关档文件编成空 TU，
# 镜像逐字节不变（arkrtos_config.h 里有同样的 #error 兜住）。
LDRVFS ?= 0
ifeq ($(LDRVFS),1)
BLK := 1
VFS := 1
ifeq ($(LDRV),1)
else
$(error LDRVFS=1 requires LDRV=1: /sys exports the driver shim's registries)
endif
endif

ELF   := $(BUILD)/ark_imx6ull_kernel.elf
LDSCR := $(BUILD)/link.ld

INCLUDES := -Ikernelsrc/include \
            -Iconfig \
            -Iboard/imx6ull_100ask \
            -Ikernelsrc/port/arm/cortex-a7 \
            -Iexample/qemu_imx6ull_ark \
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

# linuxshim 的头目录只在开档时进搜索路径：关档时任何 `#include <linux/...>`
# 都必须当场报错，而不是被这层悄悄满足（那是"功能没开却编过了"）。
ifeq ($(LDRV),1)
INCLUDES += -Ikernelsrc/linuxshim/include
endif

.DEFAULT_GOAL := all

CFLAGS := $(ARCH_FLAGS) -g -O2 -ffreestanding -fno-common -nostdlib -nostartfiles \
          -fno-builtin -ffunction-sections -fdata-sections -Wall -MMD -MP \
          -DARKRTOS_BOARD_CONFIG='"arkrtos_board_config.h"' \
          -DARKRTOS_USE_PRIV=$(PRIV) \
          -DARKRTOS_USE_A7_USER_FAULT=$(UFAULT) \
          -DARKRTOS_USE_MMU_PER_TASK=$(MMU) \
          -DARKRTOS_USE_A7_FPU=$(FPU) \
          -DARKRTOS_USE_PAGING=$(PAGING) \
          -DARKRTOS_USE_BLK=$(BLK) \
          -DARKRTOS_USE_VFS=$(VFS) \
          -DARKRTOS_USE_ELF=$(LX) \
          -DARKRTOS_USE_LINUX_ABI=$(LX) \
          -DARKRTOS_LINUX_ABI_ARM_EABI=$(LX) \
          -DARKRTOS_USE_EXIT_CODE=$(EXITCODE) \
          -DARKRTOS_USE_LINUX_DRV=$(LDRV) -DARKRTOS_USE_IRQ=$(IRQ) \
          -DARKRTOS_USE_LDRVFS=$(LDRVFS) \
          -DARK_RAMFS_FILE_CAP=131072 \
          -include arkrtos_board_config.h \
          -DLFS_NO_MALLOC -DLFS_NO_ASSERT -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR

ASFLAGS := $(ARCH_FLAGS) -g -x assembler-with-cpp \
           -DARKRTOS_BOARD_CONFIG='"arkrtos_board_config.h"' \
           -DARKRTOS_USE_PRIV=$(PRIV) \
           -DARKRTOS_USE_A7_USER_FAULT=$(UFAULT) \
           -DARKRTOS_USE_MMU_PER_TASK=$(MMU) \
           -DARKRTOS_USE_A7_FPU=$(FPU) \
           -DARKRTOS_USE_PAGING=$(PAGING) \
           -DARKRTOS_USE_BLK=$(BLK) \
           -DARKRTOS_USE_VFS=$(VFS) \
           -DARKRTOS_USE_ELF=$(LX) \
           -DARKRTOS_USE_LINUX_ABI=$(LX) \
           -DARKRTOS_LINUX_ABI_ARM_EABI=$(LX) \
           -DARKRTOS_USE_EXIT_CODE=$(EXITCODE) \
           -include arkrtos_board_config.h \
          -DMDK_TRACE_ENABLE=1 -DMDK_TRACE_BACKEND_BUFF=1 \
          -DMDK_TRACE_USE_RDTIME=1 -DMDK_TRACE_CPU_HZ=62500000u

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
	kernelsrc/port/arm/cortex-a7/arkrtos_port.c \
	kernelsrc/port/arm/cortex-a7/arkrtos_a7_paging.c \
	kernelsrc/components/ark_vfs/src/ark_vfs_core.c \
	kernelsrc/components/ark_vfs/fsdrv/fat/ark_vfs_fat.c \
	kernelsrc/components/ark_vfs/fsdrv/ext2/ark_vfs_ext2.c \
	kernelsrc/components/ark_vfs/src/ark_vfs_ramfs.c \
	kernelsrc/components/ark_vfs/port/ark_vfs_port_arkrtos.c \
	kernelsrc/components/ark_vfs/port/ark_vfs_devfs.c \
	kernelsrc/components/ark_vfs/port/ark_vfs_ldrvfs.c \
	kernelsrc/port/arm/cortex-a7/arkrtos_a7_platform.c \
	board/imx6ull_100ask/arkrtos_board.c \
	board/imx6ull_100ask/drvgpio_mxc.c \
	board/imx6ull_100ask/drvgpiokey.c \
	board/imx6ull_100ask/drvi2c_imx.c \
	board/imx6ull_100ask/drvtmp105.c \
	board/imx6ull_100ask/drvspi_imx.c \
	board/imx6ull_100ask/drvspiflash.c \
	example/qemu_imx6ull_ark/main.c \
	example/qemu_mps2_an386/libc_shim.c \
	example/qemu_mps2_an386/kernel_stubs.c

SRCS_S := \
	kernelsrc/port/arm/cortex-a7/arkrtos_context.S \
	example/qemu_imx6ull_ark/start.S

OBJS := $(addprefix $(BUILD)/,$(addsuffix .o,$(basename $(SRCS_C) $(SRCS_S))))

# ---- 编译参数指纹：换了开关就必须重编，不准复用上一套开关的 .o ----------
# 依赖图救不了这件事：.d 只记头文件、不记命令行，所以改了 ARCH_FLAGS 或
# CFLAGS 而文件时间戳没变时，旧 .o 会被原样复用。这里按 CFLAGS + INCLUDES
# 的 cksum 落一个戳，戳一变就按当前时间重写它，让所有 .o 都比它旧 = 全量重编。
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

$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) $(INCLUDES) -c $< -o $@

# 链接脚本常量：数值由分区头 + 板级配置头求出来（与内核同源）
LDCONST := $(BUILD)/ldconsts.h

$(LDCONST): example/qemu_riscv32/gen_ldconsts.py config/arkrtos_partition.h board/imx6ull_100ask/arkrtos_board_config.h
	@mkdir -p $(BUILD)
	# 末尾的分号是必需的：MinGW 版 make 3.82 对"没有 shell 元字符"的命令走
	# CreateProcess 快路径，而本机 python 装在含非 ASCII 字符的目录里，快路径
	# 定位不到；交给 sh 才能按 PATH 正常解析。
	python example/qemu_riscv32/gen_ldconsts.py --output $@ --board board/imx6ull_100ask/arkrtos_board_config.h ;

$(LDSCR): example/qemu_imx6ull_ark/link.ld.in $(LDCONST)
	@mkdir -p $(BUILD)
	$(CC) -E -P -x c -I$(BUILD) $< -o $@

# ---- Linux 可执行文件夹具（LX=1）：ARM EABI hello ----
# 与 LA64 示例同一条链路：宿主上编成静态 ELF -> 转成内核镜像里的字节数组
# -> 演示任务写进 ramfs -> arkrtos_elf_exec 按路径装载。装载器读的是文件，
# 不是这个数组；数组只负责把文件运到板子上。链接基址必须是分页窗口的 VA
# （0x40000000），否则段落在窗口外、绑定后会立刻取指中止。
LXWIN       ?= 0x40000000
LXHELLO_SRC := example/qemu_imx6ull_ark/elf/linux_hello_arm.c
LXHELLO_ELF := $(BUILD)/linux_hello_arm.elf
LXHELLO_H   := $(BUILD)/linux_hello_arm_blob.h

# 第二份夹具：信号端到端（rt_sigaction / kill / 处理函数 / rt_sigreturn /
# 默认动作）。它单独一个 ELF 而不是塞进 hello：两份夹具各自失败时，串口上
# 的读数是分开的，谁挂了能立刻分辨；合在一起挂了只能重跑再猜。
LXSIG_SRC   := example/qemu_imx6ull_ark/elf/linux_signal_arm.c
LXSIG_ELF   := $(BUILD)/linux_signal_arm.elf
LXSIG_H     := $(BUILD)/linux_signal_arm_blob.h

# 第三份夹具：Linux ARM EABI 兼容面（T149）—— 身份/系统信息、时钟与睡眠、
# brk/mmap2/mprotect、文件与目录（openat/statx/getdents64/dup3/fcntl）、
# 管道、getrandom、错误面与档位边界（clone/futex/pselect6 关档回 -ENOSYS）。
# 同样单独一份 ELF：它挂了不遮住前两份的读数。
LXCOMPAT_SRC := example/qemu_imx6ull_ark/elf/linux_compat_arm.c
LXCOMPAT_ELF := $(BUILD)/linux_compat_arm.elf
LXCOMPAT_H   := $(BUILD)/linux_compat_arm_blob.h

$(LXHELLO_ELF): $(LXHELLO_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(ARCH_FLAGS) -O2 -ffreestanding -nostdlib -nostartfiles -fno-builtin \
	      -ffunction-sections -fdata-sections -Wl,--gc-sections \
	      -Wl,-Ttext=$(LXWIN) -Wl,-e,_start -Wl,--strip-all \
	      -o $@ $<

$(LXSIG_ELF): $(LXSIG_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(ARCH_FLAGS) -O2 -ffreestanding -nostdlib -nostartfiles -fno-builtin \
	      -ffunction-sections -fdata-sections -Wl,--gc-sections \
	      -Wl,-Ttext=$(LXWIN) -Wl,-e,_start -Wl,--strip-all \
	      -o $@ $<

$(LXCOMPAT_ELF): $(LXCOMPAT_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(ARCH_FLAGS) -O2 -ffreestanding -nostdlib -nostartfiles -fno-builtin \
	      -ffunction-sections -fdata-sections -Wl,--gc-sections \
	      -Wl,-Ttext=$(LXWIN) -Wl,-e,_start -Wl,--strip-all \
	      -o $@ $<

# elf_blob.py 只做「二进制 -> C 数组」，与架构无关，直接复用 LA64 示例的那份。
$(LXHELLO_H): $(LXHELLO_ELF) example/qemu_loongarch64/elf_blob.py
	python example/qemu_loongarch64/elf_blob.py --input $(LXHELLO_ELF) \
	       --output $@ --name ark_example_linux_hello_arm ;

$(LXSIG_H): $(LXSIG_ELF) example/qemu_loongarch64/elf_blob.py
	python example/qemu_loongarch64/elf_blob.py --input $(LXSIG_ELF) \
	       --output $@ --name ark_example_linux_signal_arm ;

$(LXCOMPAT_H): $(LXCOMPAT_ELF) example/qemu_loongarch64/elf_blob.py
	python example/qemu_loongarch64/elf_blob.py --input $(LXCOMPAT_ELF) \
	       --output $@ --name ark_example_linux_compat_arm ;

ifeq ($(LX),1)
$(BUILD)/example/qemu_imx6ull_ark/main.o: $(LXHELLO_H) $(LXSIG_H) $(LXCOMPAT_H)
endif

$(ELF): $(OBJS) $(LDSCR)
	$(CC) $(ARCH_FLAGS) -T $(LDSCR) -Wl,--gc-sections -nostdlib -nostartfiles -o $@ $(OBJS) -lgcc

size: $(ELF)
	$(SIZE) $<

disasm: $(ELF)
	$(OBJDUMP) -d $< > $(BUILD)/ark_imx6ull_kernel.dis

# -kernel 只吃文件名：含中文的绝对路径 QEMU 打不开，所以先 cd 进构建目录。
# -icount shift=3：把虚拟时间钉在指令数上（1 条指令 = 2^3 = 8 ns，即等效
# 125 MIPS，与 Cortex-A7 在 QEMU 上的实际速率同量级）。
#
# **这里刻意不用 shift=auto**：auto 会按实测「每秒执行多少条指令」反推 shift，
# 而本 guest 的空闲循环是 WFI —— icount 的 sleep=on 会把 WFI 的停顿也算成
# 虚拟时间，于是 auto 把 shift 估得极大（1 条指令 = 数百 µs 到整秒）。之后
# 每条指令都跨过不止一个 500 µs 节拍，CPU 变成「执行 1 条指令 → 进 1 次节拍
# 中断」的活锁；带栈守卫时（节拍体要扫整块栈）更会一路恶化，最终在打印现场
# 的代码上二次取数中止。实测同一镜像 shift=auto 数秒内必崩、shift=3 稳定
# 跑出 d_tick≈1000 / d_ms≈500 / svc_ok。这是观测口径问题，不是内核缺陷。
QEMU_ICOUNT ?= shift=3

run: $(ELF)
	cd $(BUILD) && "$(QEMU)" -M mcimx6ul-evk -m 512M -display none \
		-icount $(QEMU_ICOUNT) -serial file:out.txt -kernel $(notdir $(ELF))

clean:
	rm -rf $(BUILD) 2>/dev/null || true

-include $(OBJS:.o=.d)
