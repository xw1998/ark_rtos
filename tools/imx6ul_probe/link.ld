/* i.MX6UL：DDR 从 0x80000000 起。-kernel 收 ELF 并按 ENTRY 起 CPU。
   .text.start 必须排在最前，_reset 才会落在镜像入口。 */
ENTRY(_reset)
SECTIONS
{
    . = 0x80000000;
    .text : { *(.text.start) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss : { *(.bss*) *(COMMON) }
}
