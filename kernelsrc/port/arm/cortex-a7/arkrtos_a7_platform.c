/* Ark RTOS - ARM Cortex-A7 平台层实现
 *
 * 这一层只写 **ARMv7-A 架构** 的代码（向量表、短描述符 MMU、GIC-400 的
 * 寄存器布局、CP15 CNTP 定时器）；「是哪颗芯片、寄存器译到哪、DDR 有多宽」
 * 全部来自板级的 `arkrtos_a7_platform_cfg.h`，本文件不出现任何 SoC 地址。
 * -----------------------------------------------------------------------------
 * 顺序上这些函数必须在开中断之前全部做完：控制台 → 向量表 → MMU → GIC → GPT。
 * 倒过来做的后果是「第一条中断进来时向量表还没装」，QEMU 会把 lr 指到 0x4
 * 之类的地方，读起来像是别的问题。
 * ------------------------------------------------------------------------- */

#include "arkrtos_a7_platform.h"   /* 同时兜底 ARKRTOS_USE_MMU_PER_TASK 的默认 0 */
/* 只取分区几何（ARKRTOS_TASK_MAX_NUM / CHIP_FLASH_BASE / CHIP_FLASH_SIZE），
 * **不**包含 arkrtos_config.h：本文件也被 tools/qemu_a7_boot_gate.py 单独编
 * （那一档没有内核，只有平台层），把整本内核配置拉进来会让「平台层能否独立
 * 成立」这件事失去意义，也会把无关的配置告警带进那一档。 */
#include "arkrtos_partition.h"

#define REG(addr) (*(volatile uint32_t *)(addr))

/* ============================== 控制台 ============================== */
/* i.MX6UL UART 寄存器偏移：UTXD 0x40 / UCR1 0x80 / UCR2 0x84 / UCR3 0x88 / USR1 0x94
 *
 * 不轮询 USR1.TDRE 的原因写在这里而不是注释掉了：QEMU 的 imx 串口模型不置位
 * 发送就绪位，轮询会永远自旋；写 UTXD 之后给一段空循环对打印足够（实测
 * 20 万字符以内无丢字，见 docs/QEMU模拟器移植与验证.md §14.4）。 */
#define UART_UTXD   (A7_UART1_BASE + 0x40u)
#define UART_UCR1   (A7_UART1_BASE + 0x80u)
#define UART_UCR2   (A7_UART1_BASE + 0x84u)
#define UART_UCR3   (A7_UART1_BASE + 0x88u)

void a7_console_init(void)
{
    REG(UART_UCR1) = 0u;
    /* UCR2 = 0x0027：SRST 位不置；RXE|TXE|IRTS|WS(8 位)|STOP(1 位) */
    REG(UART_UCR2) = 0x0027u;
    /* UCR3 = 0x0700：RXDMUXSEL|ADNIMP|RXDMAEN 之类按参考手册的常见初值 */
    REG(UART_UCR3) = 0x0700u;
}

void a7_putc(char c)
{
    volatile uint32_t i;
    REG(UART_UTXD) = (uint32_t)(uint8_t)c;
    for (i = 0u; i < 2000u; i++) {
        /* 空循环：见上面的说明 */
    }
}

void a7_puts(const char *s)
{
    while (*s != '\0') {
        a7_putc(*s++);
    }
}

void a7_putu(uint32_t v)
{
    char b[11];
    int n = 0;
    if (v == 0u) {
        a7_putc('0');
        return;
    }
    while (v != 0u && n < 10) {
        b[n++] = (char)('0' + (char)(v % 10u));
        v /= 10u;
    }
    while (n != 0) {
        a7_putc(b[--n]);
    }
}

void a7_putx(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    int shift;
    int started = 0;
    a7_puts("0x");
    for (shift = 28; shift >= 0; shift -= 4) {
        uint32_t d = (v >> (uint32_t)shift) & 0xFu;
        if (d != 0u || started != 0 || shift == 0) {
            a7_putc(hex[d]);
            started = 1;
        }
    }
}

/* ============================== 异常向量 ============================== */
extern void _vectors(void);

void a7_vectors_install(void)
{
    /* VBAR（CP15 c12 c0 0）。A-profile 用汇编指令装，C 里只能内联。 */
    __asm__ volatile ("mcr p15, 0, %0, c12, c0, 0" :: "r" (&_vectors) : "memory");
    __asm__ volatile ("isb" ::: "memory");
}

void a7_fault(uint32_t tag)
{
    /* 芯片名来自板级配置：读数里看到哪一行，就知道是哪颗芯片的平台层倒了。 */
    a7_puts(A7_FAULT_TAG);
    a7_putx(tag);
    a7_puts(" (halt)\n");
    for (;;) {
        __asm__ volatile ("wfi");
    }
}

/* ============================== MMU ============================== */
/* 短描述符一级表：4096 条，每条管 1 MiB。放 .bss，16 KB 对齐（TTBR0 要求
 * [13:0] 为 0，即 16 KB 对齐）。
 *
 * 映射是三段恒等：
 *   0x00000000..0x7FFFFFFF  设备内存（XN、不缓存）—— 向量表、外设都在这一带
 *   0x80000000..0x9FFFFFFF  普通内存（WB-WA、可执行）—— DDR 与本镜像所在
 *   0xA0000000..0xFFFFFFFF  设备内存（XN、不缓存）—— A7 私有区（GIC）
 *
 * 为什么 0x00000000 那一带也叫「设备」：i.MX6UL 的 ROM/OCRAM/外设都在 0..0x7FFFFFFF，
 * 而本镜像被 -kernel 装到 0x80000000，所以在 M1 阶段没有任何可执行代码落在低端。
 */
#define A7_L1_ENTRIES   4096u

static uint32_t s_a7_l1[A7_L1_ENTRIES] __attribute__((aligned(16384)));

/* 短描述符的段条目位：AP[2]@15 / TEX[2:0]@14:12 / AP[1:0]@11:10 / XN@4 / C@3 / B@2 / type@1:0 */
#define SEC_AP_FULL     0x0C00u     /* AP[1:0] = 11：PL1 与 PL0 都可读写 */
#define SEC_XN          0x0010u
#define SEC_C           0x0008u
#define SEC_B           0x0004u
#define SEC_TYPE_SECTION 0x0002u
#define SEC_TEX_WBWA    (1u << 12)

static uint32_t a7_section_desc(uint32_t base, int normal)
{
    uint32_t d = (base & 0xFFF00000u) | SEC_AP_FULL | SEC_TYPE_SECTION;
    if (normal != 0) {
        d |= SEC_TEX_WBWA | SEC_C | SEC_B;
    } else {
        d |= SEC_XN;
    }
    return d;
}

void a7_mmu_init(void)
{
    uint32_t i;

    for (i = 0u; i < A7_L1_ENTRIES; i++) {
        uint32_t base = i << 20;
        /* 「普通内存窗口」是芯片事实（板级 A7_RAM_BASE/A7_RAM_END），
         * 不是架构常量：窗口内 WB-WA 可执行，窗口外按设备内存映射。 */
        int normal = (base >= A7_RAM_BASE && base < A7_RAM_END) ? 1 : 0;
        s_a7_l1[i] = a7_section_desc(base, normal);
    }

    __asm__ volatile ("dsb" ::: "memory");
    /* TTBCR = 0：TTBR0 管整段，短描述符 */
    __asm__ volatile ("mcr p15, 0, %0, c2, c0, 2" :: "r" (0u));
    /* TTBR0 = 一级表物理地址（恒等映射，VA 即 PA） */
    __asm__ volatile ("mcr p15, 0, %0, c2, c0, 0" :: "r" (s_a7_l1));
    /* DACR = 全 client（0b01 每两位）：不用域保护，M1 阶段不引入额外变量 */
    __asm__ volatile ("mcr p15, 0, %0, c3, c0, 0" :: "r" (0x55555555u));
    __asm__ volatile ("isb" ::: "memory");

    /* SCTLR：只置 M（bit0）。I-cache / D-cache / 分支预测全部保持关闭——
     * 开 D-cache 要配 clean+invalidate 与页属性回写，属 M2 的事；M1 只要
     * 「翻译生效」这一个结论，多开一样东西就多一个变量。 */
    {
        uint32_t sctlr;
        __asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r" (sctlr));
        sctlr |= 0x1u;
        sctlr &= ~0x2u;             /* A：不要求对齐检查 */
        __asm__ volatile ("mcr p15, 0, %0, c1, c0, 0" :: "r" (sctlr) : "memory");
    }
    __asm__ volatile ("isb" ::: "memory");
}

uint32_t a7_mmu_sctlr(void)
{
    uint32_t sctlr;
    __asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r" (sctlr));
    return sctlr;
}

/* 一级表只读访问：分页后端拿它当「每空间页表」的底稿。 */
const uint32_t *a7_mmu_kernel_l1(void)
{
    return s_a7_l1;
}

/* ============================ MMU 按任务页表 ============================
 * 内核表（s_a7_l1）把所有段都写成 AP=0b011（PL1 与 PL0 都可读写），所以只打开
 * ARKRTOS_USE_PRIV 时用户任务**照样能读写整个物理空间** —— 特权级挡的是「谁在
 * 访问」，挡不住「访问哪里」。这一段给每个用户任务单独编一张一级表（外加一张
 * 二级表），把权限收成：
 *
 *   物理区域                                        该用户任务的权限
 *   ----------------------------------------------  ----------------------------
 *   镜像区 [CHIP_FLASH_BASE, +CHIP_FLASH_SIZE)      PL0 只读、可执行（用户代码/常量）
 *   该任务登记的那一页 4 KB                          PL0 可读写
 *   该任务登记的那一页 4 KB（可选，register_ro）      PL0 只读、不可执行；PL1 仍可写
 *   其它一切（内核 .data/.bss、别的任务的页、       PL1 独占（用户访问 = 权限中止，
 *   外设 MMIO、SLOT_RAM 里别的镜像窗口…）             DABT，fsr=permission）
 *
 * 为什么每任务一张表：用户页由调用方按任务登记（正式路径里就是该镜像自己的
 * SLOT_RAM 窗口），任务之间也不该互相看见。32 张表 = 32×16 KB（一级）
 * + 32×1 KB（二级）= 544 KB .bss，KERNEL_RAM 约 7.9 MB 装得下（链接断言
 * __bss_end <= KERNEL_RAM 覆盖它）。
 *
 * 为什么以内核表为底逐条改 AP，而不是另写一套映射：恒等映射是切表时「换完表
 * 下一条指令还取得到」的唯一保证。改动只有两处（AP 位、用户页所在的 1 MiB 段
 * 换成小节表），表构建因此不需要任何锁，也不可能漏掉某个物理段。
 *
 * 已知边界（不遮掩）：
 *  1) 不复用 ASID：切表一律 TLBIALL，用户/内核来回切一次就是一次全 TLB 失效
 *     （真硅上几十微秒量级）。正确性优先的取舍，不是做不到；
 *  2) 用户代码与内核 .text 落在同一只读段 ⇒ 用户任务能跳到内核代码里执行
 *     （只读，改不了）。真正的用户/内核代码分离要等 ELF 装载路径给每个镜像
 *     单独的可执行窗口；
 *  3) 4 KB 粒度：同一 1 MiB 段里别的页必须显式登记才会映射给某个任务，未登记
 *     一律 PL1 独占；
 *  4) 页表本身在内核 .bss（PL1 独占）：用户任务读不到也改不了自己的表。
 * ==================================================================== */
#if (ARKRTOS_USE_MMU_PER_TASK == 1)

#define A7_L2_ENTRIES      256u
#define A7_PAGE_BYTES      4096u

/* 段描述符（1 MiB）的权限位 */
#define SEC_AP_PL0_RO      0x8C00u  /* AP=0b111：PL1 只读、PL0 只读（XN 保持 0） */
#define SEC_AP_PL1_ONLY    0x0400u  /* AP=0b001：只有 PL1 可读写 */

/* 小页描述符（4 KB）的权限位与属性（与上面 a7_section_desc 同一套缓存口径） */
#define PG_TYPE_SMALL      0x0002u
#define PG_AP_PL1_ONLY     0x0010u  /* AP[1:0]=0b01（只有 PL1），AP[2]=0 */
#define PG_AP_PL0_RO       0x0020u  /* AP[1:0]=0b10：PL1 读写、PL0 只读（用户写 = 权限中止） */
#define PG_AP_FULL         0x0030u  /* AP[1:0]=0b11（PL1+PL0），AP[2]=0 */
#define PG_XN              0x0001u  /* 不可执行 */
#define PG_TEX_WBWA        0x0040u  /* TEX=001 */
#define PG_C               0x0008u
#define PG_B               0x0004u
#define PG_ATTR_NORMAL     (PG_TEX_WBWA | PG_C | PG_B)

static uint32_t s_a7_l1_task[ARKRTOS_TASK_MAX_NUM][A7_L1_ENTRIES]
    __attribute__((aligned(16384)));
static uint32_t s_a7_l2_task[ARKRTOS_TASK_MAX_NUM][A7_L2_ENTRIES]
    __attribute__((aligned(1024)));
static uint32_t s_a7_l2_task_ro[ARKRTOS_TASK_MAX_NUM][A7_L2_ENTRIES]
    __attribute__((aligned(1024)));
static uint8_t  s_a7_l1_task_ready[ARKRTOS_TASK_MAX_NUM];
static uint32_t s_a7_user_page[ARKRTOS_TASK_MAX_NUM];
static uint32_t s_a7_user_ro_page[ARKRTOS_TASK_MAX_NUM];

/* 当前装的是哪张表：-1 = 内核表，>0 = 该任务号。只在切换函数里改，
 * 用来跳过「已经在这张表上」的重复写 TTBR + TLBIALL。 */
static int32_t  s_a7_mmu_active = -1;
/* 「登记了用户页但表还没建」的告警只打一次，避免异常循环里刷屏。 */
static uint8_t  s_a7_mmu_warned[ARKRTOS_TASK_MAX_NUM];

uint32_t a7_mmu_ttbr0(void)
{
    uint32_t v;
    __asm__ volatile ("mrc p15, 0, %0, c2, c0, 0" : "=r" (v));
    return v;
}

/**
* @brief 给任务登记它自己那一页用户内存（4 KB 对齐，取整页）
* @param tid  任务号（1..ARKRTOS_TASK_MAX_NUM；其它值忽略）
* @param page 页基址（低 12 位被忽略）
* @details 只记账，不建表。表在**第一次切到该任务**时建：这一刻之前该任务
*          还没跑过，没人能观察到「表还没建」这个中间态。
*/
void a7_mmu_per_task_register(int32_t tid, uint32_t page)
{
    if ((tid <= 0) || ((uint32_t)tid > (uint32_t)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    s_a7_user_page[tid - 1] = page & ~(A7_PAGE_BYTES - 1u);
    s_a7_l1_task_ready[tid - 1] = 0u;
    s_a7_mmu_warned[tid - 1] = 0u;
}

/**
* @brief 该任务登记的用户页基址（0 = 没登记）
* @details 诊断读数：门禁据此证明「两个用户任务各有一页、地址不同」。
*/
uint32_t a7_mmu_user_page(int32_t tid)
{
    if ((tid <= 0) || ((uint32_t)tid > (uint32_t)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }
    return s_a7_user_page[tid - 1];
}

/**
* @brief 再给任务登记一页用户**只读**内存（4 KB 对齐，取整页）
* @param tid  任务号（1..ARKRTOS_TASK_MAX_NUM；其它值忽略）
* @param page 页基址（低 12 位被忽略）
* @details 只记账。该页映射成 PL0 只读 / PL1 可读写：用户态能读、写就权限中止
*          （DABT），内核装载期照样写得进去。不参与用户栈与首入规则，用来在
*          同一地址空间里同时给出「可写页」和「只读页」两种权限。
*          与 a7_mmu_per_task_register 登记的可写页相同则按只读页处理。
*/
void a7_mmu_per_task_register_ro(int32_t tid, uint32_t page)
{
    if ((tid <= 0) || ((uint32_t)tid > (uint32_t)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    s_a7_user_ro_page[tid - 1] = page & ~(A7_PAGE_BYTES - 1u);
    s_a7_l1_task_ready[tid - 1] = 0u;
    s_a7_mmu_warned[tid - 1] = 0u;
}

/**
* @brief 该任务登记的只读页基址（0 = 没登记）
* @details 诊断读数：门禁据此证明「第二条 DABT 的 far 就是这页」。
*/
uint32_t a7_mmu_user_ro_page(int32_t tid)
{
    if ((tid <= 0) || ((uint32_t)tid > (uint32_t)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }
    return s_a7_user_ro_page[tid - 1];
}

/**
* @brief 该任务用户栈的栈顶（页尾；0 = 没登记页）
* @details 用户栈长在用户页尾部（向下生长），与内核帧不再共用生长区：共享
*          会让用户改写自己 trap 帧里保存的 CPSR，一条 `msr spsr` 就提权。
*          首入改写用它填帧的字 13（见 arkrtos_port.c 的 a7_first_entry_fixup）。
*/
uint32_t a7_mmu_user_stack_top(int32_t tid)
{
    uint32_t page = a7_mmu_user_page(tid);

    return (page == 0u) ? 0u : (page + A7_PAGE_BYTES);
}

/**
* @brief 建该任务的一级/二级表（幂等）
* @details 四步：内核表为底收 AP → 镜像区改 PL0 只读 → 用户页那 1 MiB 换小节表
*          并只把该任务自己那一页打开 → （可选）只读页同样按页映射。全程只写
*          本任务自己的表，不碰内核表。
*/
static void a7_mmu_task_table_build(int32_t tid)
{
    uint32_t i;
    uint32_t page = s_a7_user_page[tid - 1];
    uint32_t ro_page = s_a7_user_ro_page[tid - 1];
    uint32_t *l1 = s_a7_l1_task[tid - 1];
    uint32_t *l2 = s_a7_l2_task[tid - 1];
    uint32_t l1_idx = page >> 20;
    uint32_t page_off = (page >> 12) & 0xFFu;
    uint32_t first = (uint32_t)(CHIP_FLASH_BASE >> 20);
    uint32_t count = ((uint32_t)CHIP_FLASH_SIZE + 0xFFFFFu) >> 20;

    /* 1) 以内核表为底，所有段收成「只有 PL1」 */
    for (i = 0u; i < A7_L1_ENTRIES; i++)
    {
        uint32_t d = s_a7_l1[i];
        d &= ~((1u << 15) | (3u << 10));
        d |= SEC_AP_PL1_ONLY;
        l1[i] = d;
    }

    /* 2) 镜像区（Flash）改 PL0 只读：用户任务要在里面取指、读自己的常量 */
    for (i = 0u; i < count; i++)
    {
        uint32_t d = l1[first + i];
        d &= ~((1u << 15) | (3u << 10));
        d |= SEC_AP_PL0_RO;
        l1[first + i] = d;
    }

    /* 3) 用户页所在的 1 MiB 段换成小节表：先全 PL1，只打开本任务那一页 */
    for (i = 0u; i < A7_L2_ENTRIES; i++)
    {
        uint32_t pa = (l1_idx << 20) + (i << 12);
        l2[i] = (pa & 0xFFFFF000u) | PG_ATTR_NORMAL | PG_AP_PL1_ONLY | PG_TYPE_SMALL;
    }
    l2[page_off] = (page & 0xFFFFF000u) | PG_ATTR_NORMAL | PG_AP_FULL | PG_TYPE_SMALL;
    /* 一级表项换成「指向二级表的表描述符」：bits[1:0]=0b01、域 0、表基址 1 KB 对齐 */
    l1[l1_idx] = ((uint32_t)(unsigned long)l2 & 0xFFFFFC00u) | 0x1u;

    /* 4) 登记的只读页（可选）：PL1 读写、PL0 只读 + XN。与可写页同段就复用
     *    同一张二级表，否则给那一 1 MiB 段再建一张（同样先全 PL1 再开一页）。 */
    if (ro_page != 0u)
    {
        uint32_t ro_l1_idx = ro_page >> 20;
        uint32_t ro_off = (ro_page >> 12) & 0xFFu;
        uint32_t *ro_l2;

        if (ro_l1_idx == l1_idx)
        {
            ro_l2 = l2;
        }
        else
        {
            ro_l2 = s_a7_l2_task_ro[tid - 1];
            for (i = 0u; i < A7_L2_ENTRIES; i++)
            {
                uint32_t pa = (ro_l1_idx << 20) + (i << 12);
                ro_l2[i] = (pa & 0xFFFFF000u) | PG_ATTR_NORMAL | PG_AP_PL1_ONLY | PG_TYPE_SMALL;
            }
            l1[ro_l1_idx] = ((uint32_t)(unsigned long)ro_l2 & 0xFFFFFC00u) | 0x1u;
        }
        if (ro_off != page_off)
        {
            ro_l2[ro_off] = (ro_page & 0xFFFFF000u) | PG_ATTR_NORMAL |
                            PG_AP_PL0_RO | PG_XN | PG_TYPE_SMALL;
        }
    }

    s_a7_l1_task_ready[tid - 1] = 1u;
}

/**
* @brief 把 TTBR0 换成新表并让 TLB 全部失效
* @details 顺序不能换：写 TTBR0 之前 DSB 保证之前的访问都完成，写完之后必须
*          TLBIALL —— 旧表留下的 TLB 项与 ASID 0 相同，不刷掉就会「换了表还
*          按旧权限走」。ISB 让后续取指看见新表。
*/
static void a7_mmu_load(uint32_t ttbr)
{
    __asm__ volatile ("dsb" ::: "memory");
    __asm__ volatile ("mcr p15, 0, %0, c2, c0, 0" :: "r" (ttbr) : "memory");
    __asm__ volatile ("dsb" ::: "memory");
    __asm__ volatile ("mcr p15, 0, %0, c8, c7, 0" :: "r" (0u) : "memory");
    __asm__ volatile ("dsb" ::: "memory");
    __asm__ volatile ("isb" ::: "memory");
}

/**
* @brief 切回内核表（不重复装载）
*/
void a7_mmu_use_kernel_table(void)
{
    if (s_a7_mmu_active == -1)
    {
        return;
    }
    a7_mmu_load((uint32_t)(unsigned long)s_a7_l1);
    s_a7_mmu_active = -1;
}

/**
* @brief 切到该任务自己的表
* @return 1 = 已在该任务的表上；0 = 该任务没有登记的页（调用方应视为配置错误）
* @details 没登记用户页时**退回内核表**并打一条告警，不做静默降级：用户任务
*          若真被切上去，第一次压栈就会权限中止，读起来像无关的 bug。
*/
uint32_t a7_mmu_use_task_table(int32_t tid)
{
    if ((tid <= 0) || ((uint32_t)tid > (uint32_t)ARKRTOS_TASK_MAX_NUM) ||
        (s_a7_user_page[tid - 1] == 0u))
    {
        if ((tid > 0) && ((uint32_t)tid <= (uint32_t)ARKRTOS_TASK_MAX_NUM) &&
            (s_a7_mmu_warned[tid - 1] == 0u))
        {
            s_a7_mmu_warned[tid - 1] = 1u;
            a7_puts("[a7] mmu: task ");
            a7_putu((uint32_t)tid);
            a7_puts(" has no user page -> kernel table (isolation off for it)\n");
        }
        a7_mmu_use_kernel_table();
        return 0u;
    }
    if (s_a7_mmu_active == tid)
    {
        return 1u;
    }
    if (s_a7_l1_task_ready[tid - 1] == 0u)
    {
        a7_mmu_task_table_build(tid);
    }
    a7_mmu_load((uint32_t)(unsigned long)s_a7_l1_task[tid - 1]);
    s_a7_mmu_active = tid;
    return 1u;
}

#endif /* ARKRTOS_USE_MMU_PER_TASK */


/* ============================== GIC-400 ============================== */
#define GICD_CTLR       (A7_GIC_DIST_BASE + 0x000u)
#define GICD_TYPER      (A7_GIC_DIST_BASE + 0x004u)
#define GICD_ISENABLER  (A7_GIC_DIST_BASE + 0x100u)
#define GICD_IGROUPR    (A7_GIC_DIST_BASE + 0x080u)
#define GICD_ICFGR      (A7_GIC_DIST_BASE + 0xC00u)
#define GICD_IPRIORITYR (A7_GIC_DIST_BASE + 0x400u)
#define GICD_ITARGETSR  (A7_GIC_DIST_BASE + 0x800u)
#define GICC_CTLR       (A7_GIC_CPU_BASE + 0x000u)
#define GICC_PMR        (A7_GIC_CPU_BASE + 0x004u)
#define GICC_IAR        (A7_GIC_CPU_BASE + 0x00Cu)
#define GICC_EOIR       (A7_GIC_CPU_BASE + 0x010u)

/* GICD_TYPER.bit10 = SecurityExtn：本型号 GIC 是否带安全扩展（决定分组语义） */
uint32_t a7_gic_security_extn(void)
{
    return (REG(GICD_TYPER) >> 10) & 0x1u;
}

void a7_gic_init(void)
{
    /* 关掉再配：QEMU 的 arm_gic 在 CTLR 使能后仍允许改配置，但真硅上
     * 使能态改 PRIMASK/TARGET 未定义，按手册顺序来。 */
    REG(GICD_CTLR) = 0u;
    /* 全部中断优先级的默认值不清（复位值已可用），只设 CPU 接口的
     * 优先级掩码：0xFF ⇒ 允许所有优先级通过。 */
    REG(GICC_PMR) = 0xFFu;
    /* 分组策略：**只用 group0（安全世界的中断）**，两个使能位都开，剩下的交给
     * 向量表——IRQ 与 FIQ 两条向量共用同一个分发器（见 start.S）。
     *
     * 为什么不走 group1（Linux 在非安全世界用的那条）：GICv2 的安全世界
     * CPU 接口按规范是 group0→nFIQ、group1→nIRQ，但 QEMU 的 A7MPCore 模型
     * 对 group1 只回「HPPIR/IAR = 1022」（GICv2 里 1022 = 该中断所属的组本接口
     * 不投递），实测永不进异常；而 group0 在这个模型上直接当 nIRQ 送进来。
     *
     * 本内核自己就是最高特权的一份代码（没有 NS 世界），中断走 group0 是正当
     * 配置；把 IRQ/FIQ 两条向量接到同一处之后，两种载体的行为就一致了：
     *   真硅（安全态、TrustZone 生效）：group0 → nFIQ → FIQ 向量 → 分发器
     *   QEMU（fsl-imx6ul）：           group0 → nIRQ → IRQ 向量 → 分发器
     * 上层只看见「第 N 号中断到了」，不需要知道它从哪条线进来。 */
    REG(GICD_CTLR) = 0x3u;          /* Grp0 | Grp1；Grp1 留着不用也不会有影响 */
    REG(GICC_CTLR) = 0x3u;          /* EnableGrp0 | EnableGrp1 */
    __asm__ volatile ("dsb" ::: "memory");
    __asm__ volatile ("isb" ::: "memory");
}

void a7_gic_enable_irq(uint32_t irq, uint8_t priority)
{
    uint32_t word = irq / 32u;
    uint32_t bit = 1u << (irq % 32u);
    uint32_t sh = (irq % 4u) * 8u;

    /* IPRIORITYR / ITARGETSR 是「每字节管一个中断」的打包寄存器 */
    /* 分组：显式清成 group0（见 a7_gic_init 里那段说明）。无安全扩展的型号
     * IGROUPR 是 RAZ/WI，写 0 无害。 */
    REG(GICD_IGROUPR + ((irq / 32u) * 4u)) &= ~bit;
    /* 触发类型：PPI/SPI 都按电平（QEMU 的复位值是全 1 = 边沿，而通用定时器
     * 是电平保持的——按边沿配会在第一次之后就不再触发）。每中断 2 位，
     * 位于 ICFGR[irq/16] 的 [2*(irq%16)] 起的两位。 */
    {
        uint32_t r = GICD_ICFGR + ((irq / 16u) * 4u);
        uint32_t sh2 = (irq % 16u) * 2u;
        REG(r) = REG(r) & ~(0x3u << sh2);
    }
    REG(GICD_IPRIORITYR + (irq & ~3u)) =
        (REG(GICD_IPRIORITYR + (irq & ~3u)) & ~(0xFFu << sh)) | ((uint32_t)priority << sh);
    /* ITARGETSR 的低 8 位 = CPU 位图，只投给 CPU0 */
    REG(GICD_ITARGETSR + (irq & ~3u)) =
        (REG(GICD_ITARGETSR + (irq & ~3u)) & ~(0xFFu << sh)) | (0x01u << sh);
    REG(GICD_ISENABLER + (word * 4u)) = bit;
    __asm__ volatile ("dsb" ::: "memory");
}

uint32_t a7_gic_ack(void)
{
    return REG(GICC_IAR);
}

void a7_gic_eoi(uint32_t iar)
{
    REG(GICC_EOIR) = iar;
    __asm__ volatile ("dsb" ::: "memory");
}

/* ============================== GPT ============================== */
#define GPT_CR      (A7_GPT1_BASE + 0x00u)
#define GPT_PR      (A7_GPT1_BASE + 0x04u)
#define GPT_SR      (A7_GPT1_BASE + 0x08u)
#define GPT_IR      (A7_GPT1_BASE + 0x0Cu)
#define GPT_OCR1    (A7_GPT1_BASE + 0x10u)
#define GPT_CNT     (A7_GPT1_BASE + 0x24u)

void a7_gpt_init(uint32_t ocr1, uint32_t irq_enable)
{
    /* 先软件复位（SWR 自清）。这里**不许写成无界 while**：QEMU 的 imx_gpt 模型
     * 对 SWR 的回读行为与真砂不一致（实测 SWR 位不会自清），无界等就是一个
     * 「串口停在上一行」的死等。改成有界轮询，超时也继续走——后面的寄存器
     * 写本身就能把计数器放到已知状态。 */
    {
        uint32_t spin;
        REG(GPT_CR) = 0x80000000u;
        for (spin = 0u; spin < 10000u; spin++) {
            if ((REG(GPT_CR) & 0x80000000u) == 0u) {
                break;
            }
        }
        REG(GPT_CR) = 0u;          /* 无论 SWR 清没清，先把 EN 关掉 */
    }
    REG(GPT_IR) = 0u;
    REG(GPT_SR) = 0x3Fu;            /* W1C：清掉所有状态 */
    REG(GPT_PR) = 0u;
    REG(GPT_OCR1) = ocr1;
    if (irq_enable != 0u) {
        REG(GPT_IR) = 0x1u;        /* OF1IE */
    }
    /* CR：ENMOD=1（重新装载）+ CLKSRC=1（外设时钟）+ OM=001（比较后从 0 重计）
     *      + FRR=0（restart 模式）+ EN=1 */
    REG(GPT_CR) = (1u << 1) | (1u << 6) | (1u << 10) | 1u;
}

uint32_t a7_gpt_counter(void)
{
    return REG(GPT_CNT);
}

void a7_gpt_irq_clear(void)
{
    REG(GPT_SR) = 0x1u;             /* W1C：OF1 */
}

/* ========================= ARMv7 通用定时器 ========================= */
/* CNTP（非安全物理定时器）：TVAL 写一次就是一个周期，到期自动减到 0 并置
 * ISTATUS；频率取自 CNTFRQ（QEMU 填的是固定值，真砂由固件填）。
 * 中断号见 arkrtos_a7_platform.h 的 A7_TIMER_PPI：安全态下是 PPI 29。 */
volatile uint32_t a7_tick_reload;
volatile uint32_t a7_tick_irqn;
volatile uint32_t a7_tick_dmin = 0xFFFFFFFFu;
volatile uint32_t a7_tick_dmax;
static   uint64_t s_tick_stamp;
static   uint32_t s_tick_seen;

uint32_t a7_cntfrq(void)
{
    uint32_t v;
    __asm__ volatile ("mrc p15, 0, %0, c14, c0, 0" : "=r" (v));
    return v;
}

uint64_t a7_cntpct(void)
{
    uint32_t lo;
    uint32_t hi;
    __asm__ volatile ("mrrc p15, 0, %0, %1, c14" : "=r" (lo), "=r" (hi));
    return (((uint64_t)hi) << 32) | (uint64_t)lo;
}

void a7_timer_init(uint32_t hz)
{
    uint32_t frq = a7_cntfrq();
    uint32_t reload = (hz == 0u) ? 1000u : (frq / hz);

    if (reload == 0u) {
        reload = 1u;
    }
    a7_tick_reload = reload;

    __asm__ volatile ("mcr p15, 0, %0, c14, c2, 0" :: "r" (reload));  /* CNTP_TVAL */
    __asm__ volatile ("mcr p15, 0, %0, c14, c2, 1" :: "r" (1u));      /* CNTP_CTL: ENABLE */
    __asm__ volatile ("isb" ::: "memory");
}

/* ============================== IRQ 入口 ============================== */
volatile uint32_t a7_irq_count;
volatile uint32_t a7_last_iar;
volatile uint32_t a7_spurious;

/* 由 start.S 的 IRQ 向量调用（SVC 模式下、已保存 r0-r3/r12/lr）。
 * 这一层只认 GPT 一个中断源；其它号一律记 spurious 后 EOI，不静默吞掉。 */
void a7_irq_dispatch(void)
{
    uint32_t iar = a7_gic_ack();
    uint32_t irq = iar & 0x3FFu;

    a7_last_iar = iar;
    if (irq == 1020u || irq == 1023u) {
        /* 1020 spurious / 1023 security：没有可 EOI 的活动中断 */
        a7_spurious++;
        return;
    }
    if (irq == A7_TIMER_PPI || irq == A7_TIMER_PPI_NS) {
        /* 周期读数：先打时间戳再重装 TVAL（重装会让 ISTATUS 立刻清零，顺序
         * 反过来会把「重装开销」混进下一次的间隔里）。 */
        uint64_t now = a7_cntpct();
        if (s_tick_seen != 0u) {
            uint32_t d = (uint32_t)(now - s_tick_stamp);
            if (d < a7_tick_dmin) { a7_tick_dmin = d; }
            if (d > a7_tick_dmax) { a7_tick_dmax = d; }
        }
        s_tick_stamp = now;
        s_tick_seen = 1u;
        a7_tick_irqn = irq;
        /* 重装 TVAL 即完成一次确认（CNTP 没有独立的状态位）。
         * 29/30 两条都认：安全态是 29，无安全扩展的 GIC 上是 30。 */
        __asm__ volatile ("mcr p15, 0, %0, c14, c2, 0" :: "r" (a7_tick_reload));
        a7_irq_count++;
    } else if (irq == A7_GPT1_IRQ) {
        a7_gpt_irq_clear();
        a7_irq_count++;
    } else {
        a7_spurious++;
    }
    a7_gic_eoi(iar);
}
