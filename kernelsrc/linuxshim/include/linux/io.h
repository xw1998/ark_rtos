/**
* @file linux/io.h
* @brief Linux 驱动 shim：MMIO 访问（自研）
* @details Linux 的 `readl()/writel()` 最终是带屏障的 `*(volatile u32 *)addr`；
*          Cortex-A7 上 Linux 用 `ldr/str` + `dmb`。Ark 的驱动都在「单核 + 关
*          中断」的探测上下文里跑，且设备是 QEMU 的强序模型，所以这里落成
*          `volatile` 访问，并在 `writel` 后补一条 `dsb`（编译器屏障 + 内存
*          屏障），语义上不弱于 Linux 的 relaxed 版本。
*
*          边界：没有 `readl_poll_timeout` 之外的超时原语；不声称与 Linux 的
*          `__raw_*` 家族逐条等价（那些假定 CPU 字节序 = 设备字节序，本 shim
*          同样假定，i.MX6UL 是小端）。
*/
#ifndef _LINUX_IO_H
#define _LINUX_IO_H

#include <linux/types.h>

#if defined(__GNUC__) && !defined(_WIN32)
#define ARK_LDRV_BARRIER() __asm__ __volatile__("dsb sy" ::: "memory")
#else
#define ARK_LDRV_BARRIER() __asm__ __volatile__("" ::: "memory")
#endif

static inline u8 readb(const volatile void __iomem *addr)
{
    return *(const volatile u8 __iomem *)addr;
}

static inline u16 readw(const volatile void __iomem *addr)
{
    return *(const volatile u16 __iomem *)addr;
}

static inline u32 readl(const volatile void __iomem *addr)
{
    return *(const volatile u32 __iomem *)addr;
}

static inline void writeb(u8 value, volatile void __iomem *addr)
{
    *(volatile u8 __iomem *)addr = value;
    ARK_LDRV_BARRIER();
}

static inline void writew(u16 value, volatile void __iomem *addr)
{
    *(volatile u16 __iomem *)addr = value;
    ARK_LDRV_BARRIER();
}

static inline void writel(u32 value, volatile void __iomem *addr)
{
    *(volatile u32 __iomem *)addr = value;
    ARK_LDRV_BARRIER();
}

/* relaxed：只保证编译器不重排，不加硬件屏障 */
#define readb_relaxed(a)  (*(const volatile u8 __iomem *)(a))
#define readw_relaxed(a)  (*(const volatile u16 __iomem *)(a))
#define readl_relaxed(a)  (*(const volatile u32 __iomem *)(a))
#define writeb_relaxed(v, a) (*(volatile u8 __iomem *)(a) = (u8)(v))
#define writew_relaxed(v, a) (*(volatile u16 __iomem *)(a) = (u16)(v))
#define writel_relaxed(v, a) (*(volatile u32 __iomem *)(a) = (u32)(v))

/* 位操作：Linux 的 setbits/clrbits 语义 */
static inline void clrsetbits_le32(void __iomem *addr, u32 clear, u32 set)
{
    u32 v = readl(addr);
    v &= ~clear;
    v |= set;
    writel(v, addr);
}

static inline void setbits_le32(void __iomem *addr, u32 set)
{
    writel(readl(addr) | set, addr);
}

static inline void clrbits_le32(void __iomem *addr, u32 clear)
{
    writel(readl(addr) & ~clear, addr);
}

#endif /* _LINUX_IO_H */
