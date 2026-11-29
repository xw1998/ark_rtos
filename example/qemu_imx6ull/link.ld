/*
 * Ark RTOS - i.MX6ULL（mcimx6ul-evk）平台自检链接脚本
 *
 * 内存模型（QEMU hw/arm/fsl-imx6ul.c）：DDR 从 0x80000000 起，`-m 512M` 到
 * 0xA0000000 为止；0xA0000000 以上是 A7 私有区（GIC 等），不许当 RAM 用。
 *
 * `-kernel` 收 ELF：QEMU 按 PT_LOAD 把段搬到 paddr，然后从 ELF 入口（_reset）
 * 开始执行。所以这里只有一段 RAM，.data 的 LMA 与 VMA 相同，启动代码不需要
 * 搬运 .data。
 */

ENTRY(_reset)

__ddr_base = 0x80000000;
__stack_top = 0x9F000000;          /* DDR 内、远离镜像与 A7 私有区 */

SECTIONS
{
    . = __ddr_base;

    .text : {
        KEEP(*(.text.start))       /* 向量表 + 复位入口必须在镜像首地址 */
        *(.text .text.*)
    }

    . = ALIGN(16);
    __text_end = .;

    .rodata : {
        *(.rodata .rodata.*)
    }

    . = ALIGN(16);
    __init_array_start = .;
    .init_array : {
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
    }
    __init_array_end = .;

    . = ALIGN(16);
    .data : {
        *(.data .data.*)
    }

    . = ALIGN(16);
    __bss_start = .;
    .bss (NOLOAD) : {
        *(.bss .bss.*)
        *(COMMON)
    }
    . = ALIGN(16);
    __bss_end = .;

    __image_end = .;

    /DISCARD/ : {
        *(.ARM.exidx*)             /* 本档不用 C++ 异常展开 */
        *(.comment)
        *(.note*)
    }
}