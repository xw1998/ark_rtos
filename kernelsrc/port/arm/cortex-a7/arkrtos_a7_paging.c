/**
* @file arkrtos_a7_paging.c
* @brief Cortex-A7（ARMv7-A 短描述符）分页后端：每空间页表 + 4 KB 小页 + 帧池
* @details 这一份给 arkrtos_paging.c 提供 port 侧那一组接口，形态与 LoongArch
*          那边不同，原因写在下面三条里，读之前先看清：
*
*          1) **本 port 有真正的硬件页表遍历**。LA64 的 QEMU 载体没有 PTW，
*             所以那边靠「重写 TLB 条目」模拟每进程页表；A7 的 MMU 会自己走表，
*             于是每空间就是一张真的一级表（16 KB，4096 条 1 MiB），用户窗口
*             覆盖的那几条换成粗表描述符（coarse），指向一张 4 KB 小页的二级表
*             （1 KB，256 条）。切空间 = 写 TTBR0 + TLBIALL。
*
*          2) **内核恒等映射只有一份来源**。每空间页表以平台层那张一级表
*             （`a7_mmu_kernel_l1()`）为底逐条复制，再覆盖窗口那几条。恒等
*             映射是「换完表下一条指令还取得到」的唯一保证，抄第二份就是
*             两份真相，迟早漂移。
*
*          3) **D-cache / I-cache 在本 port 里是关的**（见 a7_mmu_init 的
*             SCTLR 写法和注释）。所以改页表不需要 clean+invalidate，只要
*             DSB → TLBIALL → ISB 就够；这不是省事，是这一档确实没有缓存
*             一致性问题。**哪天打开 D-cache，这里必须补 clean 与描述符回写**，
*             在那之前不假装它已经处理好了。
*
*          诚实边界（与 arkrtos_hal.h 的契约一致，不扩不缩）：
*            - 本档是**静态页级**：一个空间第一次 activate 时从帧池整块拿
*              窗口那么多帧并清零，此后该空间一直持有它们，直到
*              space_release。没有按需缺页（`USE_PAGING_DEMAND` 关时
*              discard/protect/map_shared/swap 在 hal 里就是宏，本文件不定义）；
*            - fork/clone 的 `space_clone` / `clone_frame` / `thread_frame` /
*              `write_space` 未实现：A7 上 Linux fork 这一档还没接，门禁
*              不测，也不在这里留一个「看着能用」的半截实现；
*            - 窗口 VA 与大小、帧池基址与帧数都由板级头给出；本文件只消费。
* @author xw
*/

#include "arkrtos_hal.h"
#include "arkrtos_def.h"
#include "arkrtos_mpu.h"
#include "arkrtos_a7_platform.h"

#if (ARKRTOS_USE_PAGING == 1)

#if (ARKRTOS_USE_MMU_PER_TASK == 1)
#error "分页后端与「MMU 按任务页表」(ARKRTOS_USE_MMU_PER_TASK) 互斥：两者都靠 TTBR0 切表"
#endif

/* ============================================================
 * 一、板级给定的几何（缺省值写在这里，板级头可覆盖）
 * @details 窗口 VA 选在 0x40000000：i.MX6UL 的 DDR 在 0x80000000、外设低端
 *          在 0x00000000~0x7FFFFFFF 的极小一段，0x40000000 一带没有设备，
 *          拿它当用户虚拟窗口不会和任何真实 MMIO 撞。窗口在每空间页表里
 *          被整段改写成 4 KB 用户页，内核表里那一段的恒等段条目不再参与。
 * ============================================================ */
#ifndef ARKRTOS_A7_PG_WIN_BASE
#define ARKRTOS_A7_PG_WIN_BASE      0x40000000u
#endif
#ifndef ARKRTOS_A7_PG_WIN_SIZE
#define ARKRTOS_A7_PG_WIN_SIZE      (4u * 1024u * 1024u)
#endif
#ifndef ARKRTOS_A7_PG_POOL_BASE
#define ARKRTOS_A7_PG_POOL_BASE     0x89000000u
#endif
#ifndef ARKRTOS_A7_PG_POOL_FRAMES
#define ARKRTOS_A7_PG_POOL_FRAMES   4096u
#endif
#ifndef ARKRTOS_PAGING_APPS_MAX
#define ARKRTOS_PAGING_APPS_MAX     4u
#endif

#if ((ARKRTOS_A7_PG_WIN_SIZE & 0xFFFFFu) != 0u)
#error "ARKRTOS_A7_PG_WIN_SIZE 必须是 1 MiB 的整数倍（二级表按 1 MiB 覆盖）"
#endif
#if ((ARKRTOS_PAGING_APPS_MAX < 1u) || (ARKRTOS_PAGING_APPS_MAX > 8u))
#error "ARKRTOS_PAGING_APPS_MAX 必须在 1..8（每空间 16 KB 一级表 + 每 MiB 1 KB 二级表）"
#endif
#if ((ARKRTOS_A7_PG_POOL_BASE + (ARKRTOS_A7_PG_POOL_FRAMES * 4096u)) > A7_RAM_END)
#error "帧池越出板级配置的 DDR 上界 A7_RAM_END"
#endif

#define A7PG_L1_ENTRIES     4096u
#define A7PG_L2_ENTRIES     256u
#define A7PG_PAGE           4096u
#define A7PG_WIN_BASE       ((uint32)ARKRTOS_A7_PG_WIN_BASE)
#define A7PG_WIN_SIZE       ((uint32)ARKRTOS_A7_PG_WIN_SIZE)
#define A7PG_WIN_L1_FIRST   (A7PG_WIN_BASE >> 20)
#define A7PG_WIN_L1_NUM     (A7PG_WIN_SIZE >> 20)
#define A7PG_WIN_PAGES      (A7PG_WIN_SIZE >> 12)
#define A7PG_SPACES         ((uint32)ARKRTOS_PAGING_APPS_MAX)
#define A7PG_POOL_BASE      ((uint32)ARKRTOS_A7_PG_POOL_BASE)
#define A7PG_POOL_FRAMES    ((uint32)ARKRTOS_A7_PG_POOL_FRAMES)
#define A7PG_NO_SPACE       0xFFFFFFFFu

/* ============================================================
 * 二、短描述符位定义
 * @details 只列本文件用到的那些；小页描述符与段描述符的 AP[2] 位置不同
 *          （段 bit15 / 小页 bit9），这一点写错的表现是「只读属性静默不生效」。
 * ============================================================ */
#define A7PG_L1_COARSE      0x00000001u
#define A7PG_L1_SECTION     0x00000002u
#define A7PG_L2_SMALL       0x00000002u
#define A7PG_AP2_SEC        (1u << 15)
#define A7PG_AP2_PAGE       (1u << 9)
/* TEX[2:0] 在两种描述符里位置不同：段 14:12，小页 8:6。
 * 写错的表现不是报错，而是「小页的 PA 第 12 位被 TEX 顶掉」——地址整块平移
 * 一个页，看起来像随机故障，所以两套宏分开定义，不许混用。 */
#define A7PG_TEX_WBWA       (1u << 12)   /* 段描述符的 TEX=001（WB-WA） */
#define A7PG_TEX_WBWA_PAGE  (1u << 6)    /* 小页描述符的 TEX=001（WB-WA） */
#define A7PG_C              (1u << 3)
#define A7PG_B              (1u << 2)
#define A7PG_XN_SEC         (1u << 4)
#define A7PG_XN_PAGE        (1u << 0)
/* 用户页：AP[1:0] = 11（PL1 与 PL0 都可读写），AP[2] = 0 */
#define A7PG_AP_USER_RW     0x00000030u
/* 内核页：AP[1:0] = 01（PL0 不可访问，PL1 可读写），AP[2] = 0 */
#define A7PG_AP_KERN_RW     0x00000010u
#define A7PG_AP_KERN_RO     (A7PG_AP_KERN_RW | A7PG_AP2_PAGE)

/* ============================================================
 * 三、表与账本
 * ============================================================ */
static uint32 s_a7pg_kern_l1[A7PG_L1_ENTRIES] __attribute__((aligned(16384)));
static uint32 s_a7pg_l1[A7PG_SPACES][A7PG_L1_ENTRIES] __attribute__((aligned(16384)));
static uint32 s_a7pg_l2[A7PG_SPACES][A7PG_WIN_L1_NUM][A7PG_L2_ENTRIES]
    __attribute__((aligned(1024)));

static uint8  s_a7pg_l1_ready[A7PG_SPACES];
static uint32 s_a7pg_space_pa[A7PG_SPACES];      /* 窗口帧基址；0 = 还没拿 */
static uint32 s_a7pg_active = A7PG_NO_SPACE;     /* 当前装在 TTBR0 上的空间 */

/* 帧池：4 KB 帧，按字节记「已占用」。4096 帧 = 16 KB 账本。 */
static uint8  s_a7pg_pool_used[A7PG_POOL_FRAMES];
static uint32 s_a7pg_pool_used_n;

/* 动态 MMIO 别名（pmap map 那条路）：一条 1 MB / 256 条小页的二级表。
 * 槽位按「覆盖的 1 MB 基址」分配，最多 8 块（够 VFS/UART/GPIO 这类设备窗口）。 */
#define A7PG_DYN_SLOTS      8u
static uint32 s_a7pg_dyn_l2[A7PG_DYN_SLOTS][A7PG_L2_ENTRIES] __attribute__((aligned(1024)));
static uint32 s_a7pg_dyn_base[A7PG_DYN_SLOTS];   /* 该表覆盖的 1 MiB 基址 */
static uint32 s_a7pg_dyn_sec[A7PG_DYN_SLOTS];    /* 原来的段描述符（撤销时还原） */
static uint8  s_a7pg_dyn_used[A7PG_DYN_SLOTS];   /* 槽位是否占用 */
static uint8  s_a7pg_dyn_cnt[A7PG_DYN_SLOTS];    /* 该块里登记了几页 */
static uint32 s_a7pg_dyn_mask[A7PG_DYN_SLOTS][8];/* 256 位：哪一页是登记过的 */
static uint32 s_a7pg_dyn_pages;                  /* 全局登记页数（读数） */

/* ============================================================
 * 四、底层动作
 * ============================================================ */
static void a7pg_barrier(void)
{
    __asm__ volatile ("dsb" ::: "memory");
}

static void a7pg_sync(void)
{
    __asm__ volatile ("isb" ::: "memory");
}

/** 整 TLB 失效（短描述符：MCR p15,0,Rt,c8,c7,0 = TLBIALL）。
 *  @note 本 port 不用 ASID，切空间只能整表失效。真硅上这一条是几十微秒量级，
 *        正确性优先的取舍写在 a7_mmu_init 的「已知边界」里，口径一致。 */
static void a7pg_tlb_flush_all(void)
{
    __asm__ volatile ("mcr p15, 0, %0, c8, c7, 0" :: "r" (0u) : "memory");
}

static void a7pg_set_ttbr0(uint32 pa)
{
    __asm__ volatile ("mcr p15, 0, %0, c2, c0, 0" :: "r" (pa) : "memory");
}

static uint32 a7pg_get_ttbr0(void)
{
    uint32 v;
    __asm__ volatile ("mrc p15, 0, %0, c2, c0, 0" : "=r" (v));
    return v;
}

/** 把一张表装进 TTBR0 并让旧翻译失效 */
static void a7pg_load(uint32 table_pa)
{
    a7pg_set_ttbr0(table_pa);
    a7pg_barrier();
    a7pg_tlb_flush_all();
    a7pg_sync();
}

/** 当前生效视图的一级表（内核视图 = 无空间装在上面） */
static const uint32 *a7pg_cur_l1(void)
{
    if (s_a7pg_active < A7PG_SPACES)
    {
        return s_a7pg_l1[s_a7pg_active];
    }

    return s_a7pg_kern_l1;
}

/* ============================================================
 * 五、表构建
 * ============================================================ */

/** 内核表 = 平台层恒等映射表的逐条副本（16 KB 拷贝，只在 init 与别名变更时做） */
static void a7pg_kern_build(void)
{
    const uint32_t *src = a7_mmu_kernel_l1();
    uint32 i;

    for (i = 0u; i < A7PG_L1_ENTRIES; i++)
    {
        s_a7pg_kern_l1[i] = (uint32)src[i];
    }
}

/**
* @brief 由段描述符派生同属性的 4 KB 小页描述符
* @param sec 段描述符（属性位从这里取）
* @param pa  该页物理基址（4 KB 对齐）
* @details 属性位在两种描述符里的位置并不一一对应（XN：段 bit4 / 页 bit0；
*          AP[2]：段 bit15 / 页 bit9；AP[1:0]：段 bit11:10 / 页 bit5:4），
*          所以必须显式搬，不能整字拷贝。
*/
static uint32 a7pg_page_from_section(uint32 sec, uint32 pa)
{
    uint32 e = (pa & 0xFFFFF000u) | A7PG_L2_SMALL;

    e |= (((sec >> 12) & 0x7u) << 6);      /* TEX[2:0]：段 14:12 -> 页 8:6 */
    e |= (sec & 0x00000008u);              /* C 位置相同（bit3） */
    e |= (sec & 0x00000004u);              /* B 位置相同（bit2） */
    if ((sec & A7PG_XN_SEC) != 0u)
    {
        e |= A7PG_XN_PAGE;
    }
    e |= (((sec >> 10) & 0x3u) << 4);      /* AP[1:0]：段 11:10 -> 页 5:4 */
    if ((sec & A7PG_AP2_SEC) != 0u)
    {
        e |= A7PG_AP2_PAGE;
    }

    return e;
}

/**
* @brief 按「内核恒等表 + 用户窗口小页」编一张空间表
* @param space 空间号（0 .. A7PG_SPACES-1）
* @details 先在整表上复制内核视图（保证恒等映射在切表前后一字不变），再把窗口
*          覆盖的那几条一级表项换成粗表描述符。窗口内每一页都指向该空间自己的
*          帧，属性是 PL0/PL1 可读写、可执行、普通内存。二次表与一级表在建完
*          后才装进 TTBR0（见 a7pg_install），构建期没有并发现场。
*/
static void a7pg_space_build(uint32 space)
{
    uint32 i;
    uint32 n;

    for (i = 0u; i < A7PG_L1_ENTRIES; i++)
    {
        s_a7pg_l1[space][i] = s_a7pg_kern_l1[i];
    }

    for (n = 0u; n < A7PG_WIN_L1_NUM; n++)
    {
        uint32 pa = s_a7pg_space_pa[space] + (n * A7PG_L2_ENTRIES * A7PG_PAGE);
        uint32 k;

        for (k = 0u; k < A7PG_L2_ENTRIES; k++)
        {
            s_a7pg_l2[space][n][k] = ((pa + (k * A7PG_PAGE)) & 0xFFFFF000u)
                                   | A7PG_AP_USER_RW
                                   | A7PG_TEX_WBWA_PAGE | A7PG_C | A7PG_B
                                   | A7PG_L2_SMALL;
        }

        s_a7pg_l1[space][A7PG_WIN_L1_FIRST + n] =
            ((uint32)(unsigned long)&s_a7pg_l2[space][n]) | A7PG_L1_COARSE;
    }

    a7pg_barrier();
}

/** 该空间是否在窗口 VA 里落着帧（0 = 没有） */
static uint32 a7pg_space_has_frames(uint32 space)
{
    return (space < A7PG_SPACES) ? ((s_a7pg_space_pa[space] != 0u) ? 1u : 0u) : 0u;
}

/** 给空间整块拿窗口帧并清零；已拿过就是 0 */
static int32 a7pg_space_frames(uint32 space)
{
    uint32 base = 0u;
    uint32 off;

    if (a7pg_space_has_frames(space) != 0u)
    {
        return 0;
    }

    if (arkrtos_port_paging_frame_alloc(A7PG_WIN_PAGES, &base) != 0)
    {
        return -1;
    }

    /* 帧可能刚从别的空间还回来：整段清零，用户页不许带着别人的字节 */
    for (off = 0u; off < A7PG_WIN_SIZE; off += sizeof(uint32))
    {
        *(volatile uint32 *)(unsigned long)(base + off) = 0u;
    }

    s_a7pg_space_pa[space] = base;
    return 0;
}

/** 把空间表装进 TTBR0；空间缺帧或建表失败一律 -1，不留半装状态 */
static int32 a7pg_install(uint32 space)
{
    if (space >= A7PG_SPACES)
    {
        return -1;
    }

    if (a7pg_space_frames(space) != 0)
    {
        return -1;
    }

    if (s_a7pg_l1_ready[space] == 0u)
    {
        a7pg_space_build(space);
        s_a7pg_l1_ready[space] = 1u;
    }

    if (s_a7pg_active != space)
    {
        a7pg_load((uint32)(unsigned long)s_a7pg_l1[space]);
        s_a7pg_active = space;
    }

    return 0;
}

/** 装回内核视图（内核任务跑在恒等映射上） */
static void a7pg_use_kernel(void)
{
    if (s_a7pg_active == A7PG_NO_SPACE)
    {
        return;
    }

    a7pg_load((uint32)(unsigned long)s_a7pg_kern_l1);
    s_a7pg_active = A7PG_NO_SPACE;
}

/** 内核表变了（动态别名）：所有空间表作废，当前视图立刻重建 */
static void a7pg_refresh_views(void)
{
    uint32 i;

    for (i = 0u; i < A7PG_SPACES; i++)
    {
        s_a7pg_l1_ready[i] = 0u;
    }

    if (s_a7pg_active < A7PG_SPACES)
    {
        uint32 sp = s_a7pg_active;

        a7pg_space_build(sp);
        s_a7pg_l1_ready[sp] = 1u;
        a7pg_load((uint32)(unsigned long)s_a7pg_l1[sp]);
    }
    else
    {
        a7pg_load((uint32)(unsigned long)s_a7pg_kern_l1);
    }
}

/* ============================================================
 * 六、地址翻译直读（审计 / lookup / check 共用）
 * ============================================================ */

/**
* @brief 在当前视图里走一遍页表
* @return 1 = 命中（*p_pa 填物理地址、*p_wr 填「PL1 可写」、*p_ps 填 12/20）；
*         0 = 未映射（描述符类型不认识或二级表项无效）
* @details 只读表，不改任何东西。D-cache 关闭，读表即读到最新值。
*/
static uint32 a7pg_walk(uint32 va, uint32 *p_pa, uint32 *p_wr, uint32 *p_ps)
{
    const uint32 *l1 = a7pg_cur_l1();
    uint32 d = l1[va >> 20];

    if ((d & 0x3u) == A7PG_L1_SECTION)
    {
        uint32 ap = (d >> 10) & 0x3u;
        uint32 ap2 = (d >> 15) & 0x1u;

        *p_pa = (d & 0xFFF00000u) | (va & 0x000FFFFFu);
        *p_wr = ((ap == 0x3u) && (ap2 == 0u)) ? 1u : 0u;
        *p_ps = 20u;
        return 1u;
    }

    if ((d & 0x3u) == A7PG_L1_COARSE)
    {
        const uint32 *l2 = (const uint32 *)(unsigned long)(d & 0xFFFFFC00u);
        uint32 e = l2[(va >> 12) & 0xFFu];

        if ((e & 0x3u) != A7PG_L2_SMALL)
        {
            return 0u;
        }

        {
            uint32 ap = (e >> 4) & 0x3u;
            uint32 ap2 = (e >> 9) & 0x1u;

            *p_pa = (e & 0xFFFFF000u) | (va & 0xFFFu);
            *p_wr = ((ap == 0x3u) && (ap2 == 0u)) ? 1u : 0u;
            *p_ps = 12u;
        }
        return 1u;
    }

    return 0u;
}

/** 这段 VA 是否落在「不许动态别名」的静态跨度里（窗口 / 镜像 / 数据区） */
static uint32 a7pg_static_hit(uint32 va)
{
    if ((va >= A7PG_WIN_BASE) && (va < (A7PG_WIN_BASE + A7PG_WIN_SIZE)))
    {
        return 1u;
    }
    if ((va >= (uint32)CHIP_FLASH_BASE) &&
        (va < ((uint32)CHIP_FLASH_BASE + (uint32)CHIP_FLASH_SIZE)))
    {
        return 1u;
    }
    if ((va >= (uint32)CHIP_RAM_BASE) &&
        (va < ((uint32)CHIP_RAM_BASE + (uint32)CHIP_RAM_SIZE)))
    {
        return 1u;
    }

    return 0u;
}

/* ============================================================
 * 七、对外接口：初始化 / 审计 / 地址空间
 * ============================================================ */

int32 arkrtos_port_paging_init(void)
{
    /* 平台层的 a7_mmu_init() 已经在开中断之前把恒等映射装好了；这里只做
     * 「接管」：把那张表复制成我们自己的内核表并装上去，之后动态别名有地方落。
     * 恒等映射一字不变，所以换表这一刀不会改变任何已有翻译。 */
    a7pg_kern_build();
    a7pg_load((uint32)(unsigned long)s_a7pg_kern_l1);
    s_a7pg_active = A7PG_NO_SPACE;

    if (a7pg_get_ttbr0() != (uint32)(unsigned long)s_a7pg_kern_l1)
    {
        return -3;      /* 「装上了」与「读回来对不上」必须分开报 */
    }

    return 0;
}

int32 arkrtos_port_paging_check(unsigned long base, uint32 size,
                                arkrtos_mpu_mem_t mem)
{
    uint32 va = (uint32)base;
    uint32 end;
    uint32 want_wr;

    if (size == 0u)
    {
        return -1;
    }

    end = va + size;
    if (end < va)
    {
        return -1;      /* 回绕：跨度不合理 */
    }

    want_wr = ((mem == ARKRTOS_MPU_MEM_RAM) || (mem == ARKRTOS_MPU_MEM_RAMX) ||
               (mem == ARKRTOS_MPU_MEM_PERIPH_RW)) ? 1u : 0u;

    while (va < end)
    {
        uint32 pa = 0u;
        uint32 wr = 0u;
        uint32 ps = 0u;

        if (a7pg_walk(va, &pa, &wr, &ps) == 0u)
        {
            return -1;
        }
        if ((want_wr != 0u) && (wr == 0u))
        {
            return -1;
        }
        (void)pa;
        (void)ps;
        va += A7PG_PAGE;
    }

    return 0;
}

int32 arkrtos_port_paging_alias(uint32 va, uint32 pa, arkrtos_mpu_mem_t mem)
{
    uint32 mb = va & 0xFFF00000u;
    uint32 idx = (va >> 12) & 0xFFu;
    uint32 attr;
    uint32 ap;
    uint32 e;
    int32 slot;
    uint32 i;

    if (((va & 0xFFFu) != 0u) || ((pa & 0xFFFu) != 0u))
    {
        return -1;
    }

    switch (mem)
    {
    case ARKRTOS_MPU_MEM_RAM:
        attr = A7PG_TEX_WBWA_PAGE | A7PG_C | A7PG_B;
        ap   = A7PG_AP_KERN_RW;
        break;
    case ARKRTOS_MPU_MEM_ROM:
        attr = A7PG_TEX_WBWA_PAGE | A7PG_C | A7PG_B;
        ap   = A7PG_AP_KERN_RO;
        break;
    case ARKRTOS_MPU_MEM_PERIPH_RW:
        attr = A7PG_B | A7PG_XN_PAGE;
        ap   = A7PG_AP_KERN_RW;
        break;
    case ARKRTOS_MPU_MEM_PERIPH_RO:
        attr = A7PG_B | A7PG_XN_PAGE;
        ap   = A7PG_AP_KERN_RO;
        break;
    default:
        return -1;
    }

    if (a7pg_static_hit(va) != 0u)
    {
        return -2;      /* 静态跨度不参与动态登记 */
    }

    /* 找覆盖这个 1 MB 的槽位；没有就建一个「先恒等、再改页」的表 */
    slot = -1;
    for (i = 0u; i < A7PG_DYN_SLOTS; i++)
    {
        if ((s_a7pg_dyn_used[i] != 0u) && (s_a7pg_dyn_base[i] == mb))
        {
            slot = (int32)i;
            break;
        }
    }
    if (slot < 0)
    {
        for (i = 0u; i < A7PG_DYN_SLOTS; i++)
        {
            if (s_a7pg_dyn_used[i] == 0u)
            {
                uint32 sec = s_a7pg_kern_l1[mb >> 20];
                uint32 k;

                if ((sec & 0x3u) != A7PG_L1_SECTION)
                {
                    return -1;  /* 这一 MB 已经是一张表：不是本函数的手笔 */
                }
                for (k = 0u; k < A7PG_L2_ENTRIES; k++)
                {
                    s_a7pg_dyn_l2[i][k] =
                        a7pg_page_from_section(sec, mb + (k * A7PG_PAGE));
                }
                s_a7pg_dyn_base[i] = mb;
                s_a7pg_dyn_sec[i]  = sec;
                s_a7pg_dyn_used[i] = 1u;
                s_a7pg_dyn_cnt[i]  = 0u;
                for (k = 0u; k < 8u; k++)
                {
                    s_a7pg_dyn_mask[i][k] = 0u;
                }
                slot = (int32)i;
                break;
            }
        }
    }
    if (slot < 0)
    {
        return -3;          /* 动态表满 */
    }

    e = (pa & 0xFFFFF000u) | attr | ap | A7PG_L2_SMALL;

    if ((s_a7pg_dyn_mask[slot][idx >> 5] & (1u << (idx & 31u))) != 0u)
    {
        if (s_a7pg_dyn_l2[slot][idx] == e)
        {
            return 0;       /* 一字不差的重复登记：幂等 */
        }
        /* 这个 VA 已经登记成别的物理页/属性：报错，不覆盖别人的映射 */
        return -5;
    }
    if ((s_a7pg_dyn_l2[slot][idx] & 0xFFFFF000u) !=
        ((mb + (idx * A7PG_PAGE)) & 0xFFFFF000u))
    {
        /* 这个 VA 已经登记成别的物理页/属性：报错，不覆盖别人的映射 */
        return -5;
    }

    if (s_a7pg_dyn_cnt[slot] == 0u)
    {
        s_a7pg_kern_l1[mb >> 20] =
            ((uint32)(unsigned long)&s_a7pg_dyn_l2[slot]) | A7PG_L1_COARSE;
    }
    s_a7pg_dyn_l2[slot][idx] = e;
    s_a7pg_dyn_mask[slot][idx >> 5] |= (1u << (idx & 31u));
    s_a7pg_dyn_cnt[slot]++;
    s_a7pg_dyn_pages++;
    a7pg_refresh_views();

    return 0;
}

int32 arkrtos_port_paging_unalias(uint32 va)
{
    uint32 mb = va & 0xFFF00000u;
    uint32 idx = (va >> 12) & 0xFFu;
    int32 slot;
    uint32 i;

    if ((va & 0xFFFu) != 0u)
    {
        return -1;
    }
    if (a7pg_static_hit(va) != 0u)
    {
        return -2;
    }

    slot = -1;
    for (i = 0u; i < A7PG_DYN_SLOTS; i++)
    {
        if ((s_a7pg_dyn_used[i] != 0u) && (s_a7pg_dyn_base[i] == mb))
        {
            slot = (int32)i;
            break;
        }
    }
    if (slot < 0)
    {
        return -4;
    }
    if ((s_a7pg_dyn_mask[slot][idx >> 5] & (1u << (idx & 31u))) == 0u)
    {
        return -4;      /* 这一页本来就没登记过 */
    }

    /* 还原成恒等页（幂等：本来就没登记过这一页时，写回去也是同一个值） */
    s_a7pg_dyn_l2[slot][idx] =
        a7pg_page_from_section(s_a7pg_dyn_sec[slot], mb + (idx * A7PG_PAGE));
    s_a7pg_dyn_mask[slot][idx >> 5] &= ~(1u << (idx & 31u));
    s_a7pg_dyn_cnt[slot]--;
    s_a7pg_dyn_pages--;

    if (s_a7pg_dyn_cnt[slot] == 0u)
    {
        s_a7pg_kern_l1[mb >> 20] = s_a7pg_dyn_sec[slot];
        s_a7pg_dyn_used[slot] = 0u;
    }

    a7pg_refresh_views();
    return 0;
}

uint32 arkrtos_port_paging_dyn_used(void)
{
    return s_a7pg_dyn_pages;
}

void arkrtos_port_paging_flush(uint32 base, uint32 size)
{
    /* 动态映射走的是「整表失效 + 重装」，本 port 没有「只清一段」的手段
     * （短描述符的 VA 失效指令需要精确的 MVA，而本 port 没有 ASID），
     * 所以这里是空操作 —— 契约里它就是「留给将来」的口。 */
    (void)base;
    (void)size;
}

int32 arkrtos_port_paging_activate(uint32 space)
{
    return a7pg_install(space);
}

int32 arkrtos_port_paging_switch_to(uint32 space)
{
    /* 与 activate 的差别只在「调用者此刻站在谁的栈上」：A7 的内核栈恒在
     * 恒等映射里，任务栈在用户窗口；写 TTBR0 之后紧接着的 ld 走的是新表，
     * 而新表里恒等段一字未动 —— 所以这里不需要 LA64 那种「推迟到恢复现场」
     * 的延期机制。 */
    return a7pg_install(space);
}

uint32 arkrtos_port_paging_space(void)
{
    return (s_a7pg_active < A7PG_SPACES) ? s_a7pg_active : 0u;
}

uint32 arkrtos_port_paging_space_frame(uint32 space)
{
    return a7pg_space_has_frames(space) != 0u ? s_a7pg_space_pa[space] : 0u;
}

uint32 arkrtos_port_paging_space_count(void)
{
    return A7PG_SPACES;
}

int32 arkrtos_port_paging_space_release(uint32 space)
{
    uint32 base;

    if (space >= A7PG_SPACES)
    {
        return -1;
    }
    if (s_a7pg_space_pa[space] == 0u)
    {
        return 0;       /* 没拿过帧：本来就没有可还的 */
    }

    if (s_a7pg_active == space)
    {
        a7pg_use_kernel();
    }

    base = s_a7pg_space_pa[space];
    s_a7pg_space_pa[space] = 0u;
    s_a7pg_l1_ready[space] = 0u;    /* 表里还指着那些帧，作废重建 */

    if (arkrtos_port_paging_frame_free(base, A7PG_WIN_PAGES) != 0)
    {
        return -4;
    }

    return 0;
}

uint32 arkrtos_port_paging_lookup(unsigned long va, uint32 *index, uint32 *ppn,
                                  uint32 *ps)
{
    uint32 pa = 0u;
    uint32 wr = 0u;
    uint32 page_size = 0u;

    if (a7pg_walk((uint32)va, &pa, &wr, &page_size) == 0u)
    {
        return 0u;
    }

    if (index != 0)
    {
        *index = ((uint32)va >> 12) & 0xFFu;
    }
    if (ppn != 0)
    {
        *ppn = pa >> 12;
    }
    if (ps != 0)
    {
        *ps = page_size;
    }

    return 1u;
}

unsigned long arkrtos_port_paging_window_va(void)
{
    return (unsigned long)A7PG_WIN_BASE;
}

/**
* @brief VA 段是否整段落在 App 窗口里（R3）
*
* @details 与 LA64 port 同一份契约：目的只有一个——
*          决定「切到这个任务之前要不要装窗口」，判据是
*          地址不是特权级。半截在窗口里的段不算：这种栈
*          不是「装窗口」能解决的问题。
*
* @param va  起始 VA
* @param len 长度（字节）
* @return 1 = 整段都在窗口里；0 = 不在 / 跨出 / len 为 0
*/
int32 arkrtos_port_paging_va_in_window(unsigned long va, uint32 len)
{
    unsigned long win_lo = (unsigned long)A7PG_WIN_BASE;
    unsigned long win_hi = win_lo + (unsigned long)A7PG_WIN_SIZE;

    if (len == 0u)
    {
        return 0;
    }
    if ((va < win_lo) || (va >= win_hi))
    {
        return 0;
    }
    if ((va + (unsigned long)len) > win_hi)
    {
        return 0;
    }

    return 1;
}

/* ============================================================
 * 八、帧池
 * ============================================================ */
int32 arkrtos_port_paging_frame_alloc(uint32 count, uint32 *p_base)
{
    uint32 i;
    uint32 j;
    uint32 run = 0u;

    if ((count == 0u) || (count > A7PG_POOL_FRAMES) || (p_base == 0))
    {
        return -1;
    }

    for (i = 0u; i < A7PG_POOL_FRAMES; i++)
    {
        if (s_a7pg_pool_used[i] == 0u)
        {
            run++;
            if (run == count)
            {
                break;
            }
        }
        else
        {
            run = 0u;
        }
    }

    if (run < count)
    {
        return -2;      /* 没有这么长的连续空闲段 */
    }

    i = (i - count) + 1u;
    for (j = 0u; j < count; j++)
    {
        s_a7pg_pool_used[i + j] = 1u;
    }
    s_a7pg_pool_used_n += count;
    *p_base = A7PG_POOL_BASE + (i * A7PG_PAGE);

    return 0;
}

int32 arkrtos_port_paging_frame_free(uint32 base, uint32 count)
{
    uint32 off;
    uint32 i;

    if ((count == 0u) || ((base & 0xFFFu) != 0u) || (base < A7PG_POOL_BASE))
    {
        return -1;
    }

    off = (base - A7PG_POOL_BASE) / A7PG_PAGE;
    if (((base - A7PG_POOL_BASE) % A7PG_PAGE) != 0u)
    {
        return -1;
    }
    if ((off + count) > A7PG_POOL_FRAMES)
    {
        return -1;
    }

    /* 全有或全无：一段里有一个没被分配的帧，整段拒收 */
    for (i = 0u; i < count; i++)
    {
        if (s_a7pg_pool_used[off + i] == 0u)
        {
            return -3;
        }
    }
    for (i = 0u; i < count; i++)
    {
        s_a7pg_pool_used[off + i] = 0u;
    }
    s_a7pg_pool_used_n -= count;

    return 0;
}

uint32 arkrtos_port_paging_frame_total(void)
{
    return A7PG_POOL_FRAMES;
}

uint32 arkrtos_port_paging_frame_used(void)
{
    return s_a7pg_pool_used_n;
}

/* ============================================================
 * 九、窗口对账（pair 是 8 KB，与 LA64 的读数口径一致）
 * ============================================================ */
uint32 arkrtos_port_paging_pair_total(void)
{
    return A7PG_WIN_SIZE / 8192u;
}

uint32 arkrtos_port_paging_pair_count(uint32 space)
{
    return (a7pg_space_has_frames(space) != 0u) ? (A7PG_WIN_SIZE / 8192u) : 0u;
}

uint32 arkrtos_port_paging_pair_pa(uint32 space, uint32 idx)
{
    if ((idx >= (A7PG_WIN_SIZE / 8192u)) || (a7pg_space_has_frames(space) == 0u))
    {
        return 0u;
    }

    return s_a7pg_space_pa[space] + (idx * 8192u);
}

#endif /* ARKRTOS_USE_PAGING == 1 */
