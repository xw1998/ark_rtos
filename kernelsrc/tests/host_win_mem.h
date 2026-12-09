/**
* @file host_win_mem.h
* @brief 宿主用例用的「按绝对地址映射一段可读写内存」声明
* @details 这些用例要真映射到芯片的寄存器地址（0x40003000、0x40020000、
*          0x08060000……）才能让驱动代码照常读写，因此需要 VirtualAlloc /
*          mmap MAP_FIXED 这类入口。
*
*          **刻意不 include <windows.h>**：它和 CMSIS 的头互相踩，两种顺序
*          都编不过--
*            * windows.h 先到 -- winnt.h 里 `#define ERROR 0`，而 stm32f4xx.h
*              的枚举里正好有 `ERROR = !SUCCESS`，直接 "expected identifier"；
*            * CMSIS 先到 -- core_cm4.h 把 `__I` 定义成 `volatile const`，
*              winnt.h 拉进来的 xmmintrin.h 拿 `__I` 当参数名，同样编不过。
*          用到的只有两个绝对地址映射入口，按 WinBase.h 的签名自己声明一份，
*          不把整套 Win32 头拖进内核头的地盘。
*
*          入口签名按 32 位宿主（i686 MinGW，`ARKRTOS_HOST_CC`）写：内核宿主
*          档按 ILP32 建模，`unsigned long` 与指针同宽，因此这里用
*          `unsigned long` 而不是 `SIZE_T`，以免再依赖任何 Win32 头。
*/

#ifndef KERNELSRC_TESTS_HOST_WIN_MEM_H
#define KERNELSRC_TESTS_HOST_WIN_MEM_H

#ifdef _WIN32

__declspec(dllimport) void *__stdcall VirtualAlloc(void *lpAddress,
                                                   unsigned long dwSize,
                                                   unsigned long flAllocateType,
                                                   unsigned long flProtect);
__declspec(dllimport) int __stdcall VirtualFree(void *lpAddress,
                                                unsigned long dwSize,
                                                unsigned long dwFreeType);

#define ARK_MEM_RESERVE     0x2000u
#define ARK_MEM_COMMIT      0x1000u
#define ARK_PAGE_READWRITE  0x04u

#else

#include <sys/mman.h>

#endif /* _WIN32 */

#endif /* KERNELSRC_TESTS_HOST_WIN_MEM_H */
