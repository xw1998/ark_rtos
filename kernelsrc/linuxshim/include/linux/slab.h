/**
* @file linux/slab.h
* @brief Linux 驱动 shim：内核分配器（自研）
* @details Linux 驱动在 probe 里 `devm_kzalloc()` / `kzalloc()`。RTOS 没有分页
*          分配器，这里给一块**链接期定长**的静态 arena（`ARKRTOS_LDRV_HEAP_BYTES`，
*          默认 4 KB），首次适配 + 相邻空闲块就地合并；`kfree()` 归还并合并。
*
*          为什么不像 Linux 那样"分配失败就算了"：驱动必须**可以判失败**。分配
*          失败返回 NULL，驱动按 Linux 写法 `if (!priv) return -ENOMEM;` 就地退出，
*          `devm_*` 把同一设备已分配的块按登记逆序全部退回（由总线在探测失败时
*          调用 `arkrtos_ldrv_devres_release_all(dev)`）。
*
*          边界：没有对齐保证之外的对齐控制（一律 8 字节）、没有 kmem_cache、
*          没有 SLUB 调试；`GFP_*` 标志被忽略（只有一个内存池，不允许睡眠）。
*/
#ifndef _LINUX_SLAB_H
#define _LINUX_SLAB_H

#include <linux/types.h>

#define GFP_KERNEL      0u
#define GFP_ATOMIC      0u
#define __GFP_ZERO      0u

void *kmalloc(arkrtos_uptr_t size, u32 flags);
void *kzalloc(arkrtos_uptr_t size, u32 flags);
void  kfree(const void *ptr);

#endif /* _LINUX_SLAB_H */
