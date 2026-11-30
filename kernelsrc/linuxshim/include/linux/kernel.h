/**
* @file linux/kernel.h
* @brief Linux 驱动 shim：通用宏（自研）
* @details 只放进驱动源码真正会用到的几个：位宏、容器宏、分支提示、最小/最大。
*          `container_of` 在 Linux 里靠 `offsetof` 的 GCC 扩展实现，这里同样
*          用 `__builtin_offsetof`，不假设任何 libc。
*/
#ifndef _LINUX_KERNEL_H
#define _LINUX_KERNEL_H

#include <linux/types.h>

#define BIT(nr)                 (1UL << (nr))
#define BIT_ULL(nr)             (1ULL << (nr))
#define GENMASK(h, l)           (((~0UL) << (l)) & (~0UL >> (sizeof(long) * 8 - 1 - (h))))

#define ARRAY_SIZE(arr)         (sizeof(arr) / sizeof((arr)[0]))

#undef offsetof
#define offsetof(TYPE, MEMBER)  __builtin_offsetof(TYPE, MEMBER)

#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))

#define likely(x)               __builtin_expect(!!(x), 1)
#define unlikely(x)             __builtin_expect(!!(x), 0)

#define min(a, b)               ((a) < (b) ? (a) : (b))
#define max(a, b)               ((a) > (b) ? (a) : (b))
#define min_t(type, a, b)       ((type)(a) < (type)(b) ? (type)(a) : (type)(b))
#define max_t(type, a, b)       ((type)(a) > (type)(b) ? (type)(a) : (type)(b))
#define clamp(val, lo, hi)      min(max(val, lo), hi)

#define DIV_ROUND_UP(n, d)      (((n) + (d) - 1) / (d))

#ifndef __maybe_unused
#define __maybe_unused          __attribute__((unused))
#endif
#ifndef __always_unused
#define __always_unused         __attribute__((unused))
#endif

#define pr_fmt(fmt) fmt

#endif /* _LINUX_KERNEL_H */
