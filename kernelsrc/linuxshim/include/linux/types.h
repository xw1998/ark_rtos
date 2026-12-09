/**
* @file linux/types.h
* @brief Linux 驱动 shim：内核基础类型（自研，不含任何 Linux 源码）
* @details 这一套头文件的用途只有一个：让**按 Linux 驱动写法**写的驱动源码
*          （platform_driver / gpio_chip / readl / of_*）能在 Ark RTOS 上原样
*          编译。命名与语义对齐 Linux，实现全部是本项目自写的薄层。
*
*          类型映射的口径：
*          - u8..u64 与 Linux 的 `__u8..__u64` 同宽（u64 是 unsigned long long，
*            与 long 宽度无关）；
*          - `phys_addr_t` / `resource_size_t` 取 `arkrtos_uptr_t`：32 位目标上
*            是 4 字节，64 位宿主（门禁用）是 8 字节，指针宽度语义不丢；
*          - `__iomem` 在 Ark 上为空宏（没有 sparse）。
*/
#ifndef _LINUX_TYPES_H
#define _LINUX_TYPES_H

#include "arkrtos_types.h"

typedef uint8  u8;
typedef uint16 u16;
typedef uint32 u32;
typedef unsigned long long u64;

typedef int8   s8;
typedef int16  s16;
typedef int32  s32;
typedef long long s64;

typedef arkrtos_uptr_t phys_addr_t;
typedef arkrtos_uptr_t resource_size_t;
typedef arkrtos_uptr_t dma_addr_t;

/* size_t / ssize_t：Linux 驱动签名里躲不开（`sysfs` 的 show/store 就是
 * `ssize_t (*)(..., char *buf)` 与 `size_t count`）。目标上不链接 libc，由这里
 * 给；宿主门禁里 libc 也会给同名类型（MinGW 是 i686：`size_t` 是 unsigned int、
 * `ssize_t` 是 int），所以都按标准守卫宏让位，避免 "conflicting types"。
 * 宽度取编译器内建的 __SIZE_TYPE__ / __PTRDIFF_TYPE__：这正是各 ABI 下
 * 与指针同宽的整型，与 Linux 的 `ssize_t = long`（LP64）/`int`（ILP32）一致。 */
#if !defined(_SIZE_T_DEFINED) && !defined(__SIZE_T_DEFINED)
typedef __SIZE_TYPE__ size_t;
#define _SIZE_T_DEFINED 1
#endif
#if !defined(_SSIZE_T_) && !defined(_SSIZE_T_DEFINED)
typedef __PTRDIFF_TYPE__ ssize_t;
#define _SSIZE_T_ 1
#define _SSIZE_T_DEFINED 1
#endif

#ifndef __iomem
#define __iomem
#endif

#ifndef NULL
#define NULL ((void *)0)
#endif

/* C23 起 true / false / bool 都是关键字，再 typedef / #define 一遍会被判成
 * "`bool' is a keyword with `-std=c23' onwards"（i.MX6ULL 那套例子就是用
 * -std=c23 编的）。旧标准下仍按原来的最小定义走，语义不变。 */
#if !defined(__cplusplus) && !(defined(__STDC_VERSION__) && \
                              (__STDC_VERSION__ >= 202311L))
#ifndef true
#define true  1
#endif
#ifndef false
#define false 0
#endif
typedef int bool;
#endif

#endif /* _LINUX_TYPES_H */
