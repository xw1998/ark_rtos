/**
* @file arkrtos_elf.c
* @brief ELF 装载器（32/64 位）：把 VFS 里的可执行文件搬进 App 窗口并降权起跑
* @details 装载是**流式**的：先读 64 字节 ELF 头，再按 e_phoff 读程序头表，
*          最后按每个 PT_LOAD 的 p_offset 用 arkrtos_vfs_read_at() 直接读进
*          目标地址。整份镜像从不进临时缓冲——窗口本身就只有 2 MB，
*          再备一份同尺寸的拷件既没必要，也会在 8 MB 内核 RAM 上挤掉别的东西。
*
*          为什么入口约定用 Linux 那一套（sp 指向 argc）而不是传 a0/a1：
*          任务创建路径最后落到 arkrtos_task_stack_init()，它把初始 sp 设成
*          stack_bottom + stack_size 并按 16 字节对齐。所以只要让
*          「stack_size = argv 区起点 - 栈底」，初始 sp 就正好指向 argc。
*          这样任何按 Linux crt 写的静态程序都不用为 Ark 改一行。
*
*          三条边界写死在这里，不做「尽力而为」：
*            1. 静态档只收 ET_EXEC（无 PT_INTERP）；动态档（ARKRTOS_USE_DYNLOAD）
*               收 ET_EXEC / ET_DYN + PT_INTERP，按 Linux 的约定先装解释器、
*               把 AT_PHDR/AT_BASE/AT_ENTRY 等 auxv 铺在用户栈上、入口跳解释器。
*               没有解释器文件时明确拒绝（ERR_INTERP），不半跑；
*            2. 段必须整段落在 [window_base, stack_bottom)：越过栈底就是覆盖
*               自己的栈，那不是一个可以「再想想」的情况；
*            3. p_filesz > p_memsz 直接拒绝——按 memsz 清零会把文件外的字节
*               当成数据，按 filesz 拷又会写过段尾，两种猜法都是错的。
*
* @note 开关：ARKRTOS_USE_ELF。关闭时本文件是空目标（零体积零符号），
*       打开时要求板级给出 ARKRTOS_ELF_WINDOW_BASE/SIZE，缺一个就 #error。
* @author xw
*/

#include "arkrtos_config.h"

#if (ARKRTOS_USE_ELF == 1)

#include "arkrtos_elf.h"
#include "arkrtos_task.h"
#include "arkrtos_cfg.h"
#include "arkrtos_smp_symmetric.h"   /* ARKRTOS_SMP_KERNEL_LOCK：装载段落挡住宿主核 */
#include "arkrtos_linux_abi.h"
#include "arkrtos_vfs.h"
#include "arkrtos_hal.h"             /* arkrtos_port_cpu_id()：每核暂存按核取 */
#if (ARKRTOS_USE_EXEC_SIGN == 1)
#include "arkrtos_sign.h"
#endif
#if ((ARKRTOS_USE_PAGING == 1) || (ARKRTOS_USE_MPU == 1))
#include "arkrtos_mpu.h"
#endif

/* ---------------------------------------------------------------- 编译期 */

#ifndef ARKRTOS_ELF_WINDOW_BASE
#error "ARKRTOS_USE_ELF=1 需要板级给出 ARKRTOS_ELF_WINDOW_BASE（可执行文件能落进去的地址）"
#endif
#ifndef ARKRTOS_ELF_WINDOW_SIZE
#error "ARKRTOS_USE_ELF=1 需要板级给出 ARKRTOS_ELF_WINDOW_SIZE（这块窗口有多大）"
#endif
#if (ARKRTOS_USE_PRIV != 1)
#error "ARKRTOS_USE_ELF=1 需要 ARKRTOS_USE_PRIV=1：ELF 程序必须以非特权任务起跑，否则隔离为空"
#endif

/* 栈 / argv 区 / upcall 区的默认值与窗口切分布局宏都在共享头
 * arkrtos_elf.h（T127：栈与 argv 按窗口几何自动伸缩，单一来源）。这里只留
 * 装载器自己的调度参数。 */
#ifndef ARKRTOS_ELF_TASK_PRIORITY
#define ARKRTOS_ELF_TASK_PRIORITY   (12u)
#endif

#define ARKRTOS_ELF_MAX_ARGS        (16u)
#define ARKRTOS_ELF_MAX_ARG_LEN     (256u)
/* 环境变量：execve 的第三参。数量与单串长度各有上限，超了按 E2BIG 拒绝，
 * 不静默截断；0 个环境变量是合法输入，与引入这一项之前的栈布局逐字节相同。 */
#define ARKRTOS_ELF_MAX_ENVS        (16u)
#define ARKRTOS_ELF_MAX_ENV_LEN     (256u)
#define ARKRTOS_ELF_MAX_PHNUM       (16u)

/* 解释器的根前缀。PT_INTERP 写的是绝对路径（真发行版是 /lib64/ld.so.1），而
 * 本内核的文件命名空间里不一定有 /lib64。空串 = 原样使用（默认，逐字节不变）；
 * 非空时把前缀接到绝对路径前面，语义就是 chroot 的根——只作用于解释器这一个
 * 文件，不改进程看到的路径，也不改 ld.so 自己的搜索路径。 */
#ifndef ARKRTOS_ELF_INTERP_ROOT
#define ARKRTOS_ELF_INTERP_ROOT     ""
#endif

/* ELF 常量。只用得到的这几个，不引 <elf.h>：内核不依赖宿主头。 */
#define ELF_EI_CLASS32              (1u)
#define ELF_EI_CLASS64              (2u)
#define ELF_EI_DATA_LSB             (1u)
#define ELF_TYPE_EXEC               (2u)
#define ELF_MACHINE_LOONGARCH       (258u)
#define ELF_MACHINE_RISCV           (243u)
#define ELF_PT_LOAD                 (1u)
#define ELF_PT_INTERP               (3u)
#define ELF_PT_TLS                  (7u)
#define ELF_TYPE_DYN                (3u)

/* auxv 类型（Linux UAPI）。动态链接器靠这几个数找到主程序的段表与入口。 */
#define ELF_AT_NULL                 (0u)
#define ELF_AT_PHDR                 (3u)
#define ELF_AT_PHENT                (4u)
#define ELF_AT_PHNUM                (5u)
#define ELF_AT_PAGESZ               (6u)
#define ELF_AT_BASE                 (7u)
#define ELF_AT_FLAGS                (8u)
#define ELF_AT_ENTRY                (9u)
#define ELF_AT_UID                  (11u)
#define ELF_AT_EUID                 (12u)
#define ELF_AT_GID                  (13u)
#define ELF_AT_EGID                 (14u)
#define ELF_AT_HWCAP                (16u)
#define ELF_AT_CLKTCK               (17u)
#define ELF_AT_SECURE               (23u)
#define ELF_AT_RANDOM               (25u)
#define ELF_AT_EXECFN               (31u)
#define ARKRTOS_ELF_AUX_MAX         (20u)
#define ELF_AT_RANDOM_BYTES         (16u)

/* 动态装载（PT_INTERP）是独立开关：关着时下面这些代码整段不编译，
 * 行为与以前逐位一致（PT_INTERP 仍按格式错误拒绝）。 */
#if (ARKRTOS_USE_DYNLOAD == 1)
#ifndef ARKRTOS_ELF_INTERP_BASE
#error "ARKRTOS_USE_DYNLOAD=1 需要板级给出 ARKRTOS_ELF_INTERP_BASE（解释器装载基址）"
#endif
#ifndef ARKRTOS_ELF_INTERP_SIZE
#error "ARKRTOS_USE_DYNLOAD=1 需要板级给出 ARKRTOS_ELF_INTERP_SIZE（解释器可用区间）"
#endif
#endif

/* PT_TLS 目前只在 LoongArch64 上成立：装载器要把 $tp（$r2）写成 TLS 块
 * 起始地址，而写这个槽的原语只有 la64 端口有。其它端口若被打开这一档，
 * 必须是编译期拒绝——「读得到 PT_TLS 但没人写 TP」比不支持更难查。 */
#if (ARKRTOS_USE_ELF_TLS == 1) && !defined(__loongarch__)
#error "ARKRTOS_USE_ELF_TLS=1 目前只有 LoongArch64 端口实现了 set-tp（$r2）；其它端口必须先补这个原语"
#endif

/* 解释器路径缓冲：两档都用同一个上限。关档只用来判"有没有 PT_INTERP"，
 * 打开时才是真正的路径。 */
#define ARKRTOS_ELF_INTERP_PATH_MAX (64u)

/* 一组 auxv 键值对。用 elf_word_t 存值：32 位 port 上就是 4 字节。 */
typedef struct
{
    uint32 type;
    unsigned long value;
} elf_aux_t;

/* 一次镜像测量结果：装载会落在哪一段地址上（不含内容）。 */
typedef struct
{
    unsigned long lo;   /* 最低装入地址（含） */
    unsigned long hi;   /* 最高装入地址（不含） */
    unsigned long entry;/* 加上 bias 之后的入口 */
    unsigned long phdr; /* 程序头表在内存里的地址；0 = 表不在任何 PT_LOAD 里 */
    uint32 segs;        /* PT_LOAD 段数 */
    uint16 phnum;       /* 段表条目数 */
    uint16 phentsize;   /* 每条大小 */
#if (ARKRTOS_USE_ELF_TLS == 1)
    /* PT_TLS（静态 TLS 模板）。没有 PT_TLS 时四个字段全 0。 */
    unsigned long tls_va; /* 模板装入地址 = PT_TLS p_vaddr + bias */
    uint32 tls_filesz;  /* 模板字节数（tdata） */
    uint32 tls_memsz;   /* 块总大小（tdata + tbss） */
    uint32 tls_align;   /* 段声明的对齐 */
#endif
} elf_image_t;

/* ---- 字段宽度随 class 变，语义不变 ----
 *
 * ELF32 与 ELF64 的差别只在这几个数上：头 52/64 字节、程序头 32/56 字节、
 * 地址字段 4/8 字节、argv 槽 4/8 字节。**装载流程一行都不分叉**，所以这里
 * 用一份 sizeof 宏表把差别收进来，下面的代码全部按 elf_word_t 写。
 *
 * class 的判据是 port 的 long 宽度：64 位 port 装 ELF64（LA64），32 位 port
 * 装 ELF32（RV32）。机器号另行给：32 位默认 RISC-V(243)，板级可覆盖。 */
#if (defined(__SIZEOF_LONG__) && (__SIZEOF_LONG__ > 4))
#define ELF_HOST_64                 (1)
typedef unsigned long elf_word_t;
#define ELF_EHDR_SIZE               (64u)
#define ELF_PHDR_SIZE               (56u)
#define ELF_WORD_SIZE               (8u)
#define ELF_EH_ENTRY                (24u)
#define ELF_EH_PHOFF                (32u)
#define ELF_EH_PHENTSIZE            (54u)
#define ELF_EH_PHNUM                (56u)
#define ELF_PH_OFFSET               (8u)
#define ELF_PH_VADDR                (16u)
#define ELF_PH_FILESZ               (32u)
#define ELF_PH_MEMSZ                (40u)
#define ELF_PH_ALIGN                (48u)
#else
#define ELF_HOST_64                 (0)
typedef uint32 elf_word_t;
#define ELF_EHDR_SIZE               (52u)
#define ELF_PHDR_SIZE               (32u)
#define ELF_WORD_SIZE               (4u)
#define ELF_EH_ENTRY                (24u)
#define ELF_EH_PHOFF                (28u)
#define ELF_EH_PHENTSIZE            (42u)
#define ELF_EH_PHNUM                (44u)
#define ELF_PH_OFFSET               (4u)
#define ELF_PH_VADDR                (8u)
#define ELF_PH_FILESZ               (16u)
#define ELF_PH_MEMSZ                (20u)
#define ELF_PH_ALIGN                (28u)
#endif

/* 期望的机器号。32 位的 LoongArch（LA32）是 258 号 + 32 位 class，
 * 板级把 ARKRTOS_ELF_MACHINE 覆盖过去即可，不改这里。 */
#ifndef ARKRTOS_ELF_MACHINE
#if (ELF_HOST_64 == 1)
#define ARKRTOS_ELF_MACHINE         ELF_MACHINE_LOONGARCH
#else
#define ARKRTOS_ELF_MACHINE         ELF_MACHINE_RISCV
#endif
#endif

#if (ELF_HOST_64 == 1)
#define ELF_EI_CLASS_OK             ELF_EI_CLASS64
#else
#define ELF_EI_CLASS_OK             ELF_EI_CLASS32
#endif

/* 小端读。字段宽度由 class 决定（见上面的 ELF_WORD_SIZE 表）：
 * 32 位 port 上 elf_rd64/elf_wr64 整个不参与编译 —— 那两处 `<< 32`
 * 在 32 位 unsigned long 上是未定义行为，不能只是"不调用"。 */
/* 16/32 位的读写**两档都要**：ELF32 的字段、SVC 参数块、程序头里的
 * e_phentsize 全是 32 位。它们与 port 宽度无关，所以放在条件外。
 * （曾经整段包在 ELF_HOST_64 里，32 位 port 上 elf_rd32 变成隐式声明，
 *  编译不报错、链接期才报 undefined reference —— 症状看起来像"函数忘了
 *  写"，实际是条件编译把定义吃掉了。） */
static uint32 elf_rd32(const uint8 *p)
{
    return ((uint32)p[0])
         | ((uint32)p[1] << 8)
         | ((uint32)p[2] << 16)
         | ((uint32)p[3] << 24);
}

static uint16 elf_rd16(const uint8 *p)
{
    return (uint16)(((uint16)p[0]) | ((uint16)p[1] << 8));
}

static void elf_wr32(uint8 *p, uint32 v)
{
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)((v >> 8) & 0xFFu);
    p[2] = (uint8)((v >> 16) & 0xFFu);
    p[3] = (uint8)((v >> 24) & 0xFFu);
}

/* 64 位读写在 32 位 port 上必须整个不参与编译：`<< 32` 在 32 位
 * unsigned long 上是未定义行为，不能只是"不调用"。 */
#if (ELF_HOST_64 == 1)

static elf_word_t elf_rd64(const uint8 *p)
{
    return ((unsigned long)p[0])
         | ((unsigned long)p[1] << 8)
         | ((unsigned long)p[2] << 16)
         | ((unsigned long)p[3] << 24)
         | ((unsigned long)p[4] << 32)
         | ((unsigned long)p[5] << 40)
         | ((unsigned long)p[6] << 48)
         | ((unsigned long)p[7] << 56);
}

static void elf_wr64(uint8 *p, elf_word_t v)
{
    elf_wr32(p, (uint32)(v & 0xFFFFFFFFu));
    elf_wr32(p + 4, (uint32)((v >> 32) & 0xFFFFFFFFu));
}

#endif /* ELF_HOST_64 */

/* 一个 elf_word_t 的读写：64 位 port 走上面两个，32 位 port 走 elf_rd32/
 * elf_wr32。下面所有代码只认这两个名字。 */
static elf_word_t elf_rdword(const uint8 *p)
{
#if (ELF_HOST_64 == 1)
    return elf_rd64(p);
#else
    return (elf_word_t)elf_rd32(p);
#endif
}

static void elf_wrword(uint8 *p, elf_word_t v)
{
#if (ELF_HOST_64 == 1)
    elf_wr64(p, v);
#else
    elf_wr32(p, (uint32)v);
#endif
}

/* 内核侧没有 libc：这三个小工具只在本文件用得到，不往外放。 */
static uint32 elf_strlen(const char *s)
{
    uint32 n = 0u;

    while(s[n] != '\0')
    {
        n++;
    }
    return n;
}

static void elf_memzero(uint8 *p, uint32 n)
{
    uint32 i;

    for(i = 0u; i < n; i++)
    {
        p[i] = 0u;
    }
}

static void elf_memcpy(uint8 *dst, const uint8 *src, uint32 n)
{
    uint32 i;

    for(i = 0u; i < n; i++)
    {
        dst[i] = src[i];
    }
}

/* ---------------------------------------------------------------- 状态 */

/* 实例台账，下标是地址空间号。
 *
 * U-2（2026-11-17）之前这里只有一个 s_elf_task，因为窗口只有一块，两个程序
 * 同时在一个地址空间里跑没有意义。分页后端给每块窗口一个地址空间之后，
 * 「窗口只有一块」这个前提不再成立：同一 VA 在每个空间里各指向一块物理帧，
 * 所以每个空间各自记一份实例，互不覆盖。
 *
 * 不开分页的构建里空间数就是 1，台账退化成原来的单槽，行为与以前逐位一致。 */
#if (ARKRTOS_USE_PAGING == 1)
#ifndef ARKRTOS_PAGING_APPS_MAX
#define ARKRTOS_PAGING_APPS_MAX     1u
#endif
#define ELF_INST_MAX                ARKRTOS_PAGING_APPS_MAX
#else
#define ELF_INST_MAX                1u
#endif

static int32 s_elf_task[ELF_INST_MAX];              /* 0 = 该空间空着 */
#if (ARKRTOS_USE_LINUX_FORK == 1)
/* 任务号会被复用。只记号的话，一个早已退出的实例留下的号一旦被新任务
 * 拿到，这个槽就又「活」了 —— 实测 fork 夹具有一次 clone 回 -EAGAIN：
 * 别的空间里那格记着上一个程序的号 6，而调用 clone 的正好也复用了 6，
 * 于是「那一格有活实例」被误判，两格都算占着（clone 回 -EAGAIN）。
 * 与 wait4 的做法一致：再记一份注册代次，号对上而代次对不上就不是同一个人。 */
static uint32 s_elf_gen[ELF_INST_MAX];              /* 该空间记录的实例代次 */
#endif
static arkrtos_elf_info_t s_elf_info[ELF_INST_MAX]; /* 该空间最后一次装载的读数 */
static int32 s_elf_last = -1;                       /* 最近一次装载落在哪个空间 */
/* T127：最近一次成功装载后镜像在窗口里的末尾（8 KB 对齐；0 = 还没装载过）。
 * 动态档取主程序与解释器两者的较大末尾，Linux ABI 的动态档堆基点从它接上。 */
static unsigned long s_elf_image_end = 0ul;

/* ------------------------------------------------------------ 实例台账 */

/* 任务退出后 status 回到 INVALID。懒清理：不要求退出路径回调进来，
 * 代价是一次数组读，和原来的单实例版本同量级。 */
#if (ARKRTOS_USE_LINUX_THREAD == 1)
/* 这个空间里除了 skip_id 之外还有几个活着的用户任务（U-25）。
 *
 * 为什么按需数一遍而不是维持一个计数器：计数器的每一次减都押在「每条退出
 * 路径都会回调进来」上，而这个内核里退出路径不止一条（正常 exit、mprotect
 * 故障摘任务、以及将来可能加的强制回收）。漏掉一条的表现是空间**永远**无法
 * 释放 —— 那种缺陷只在跑满一整轮 fork/exec 之后才看得见。数一遍是 O(任务表)，
 * 而且只在「组长已经死了」这条冷路径上发生。
 *
 * 判据刻意保守：非特权 + 空间号相同 + 栈顶非 0。没绑过空间的用户任务不会被
 * 误当成占用者（它们的栈顶还没被装载器设过）。 */
static uint32 elf_other_live_in(uint32 space, int32 skip_id)
{
    uint32 i;
    uint32 n = 0u;

    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        arkrtos_task_t *p = &arkrtos_task_table[i];

        if(((int32)(i + 1u)) == skip_id)
        {
            continue;
        }
        if(p->status == ARKRTOS_TASK_INVALID)
        {
            continue;
        }
        if((p->is_priv != 0u) || (p->stack_top == 0ul))
        {
            continue;
        }
#if (ARKRTOS_USE_PAGING == 1)
        if(arkrtos_paging_space_of(p) != space)
        {
            continue;
        }
#else
        (void)space;
#endif
        n++;
    }

    return n;
}
#endif

#if (ARKRTOS_USE_EXIT_CODE == 1)
/* 退出码是什么时候落账的：给 elf_slot_busy() 的宽限期用。 */
static uint32 s_elf_done_ms[ELF_INST_MAX];

/* ---- 装载结果的实例身份 ------------------------------------------------
 *
 * 读数为什么需要「实例序号」：本板实测只有一块可用空间（elf_space_capacity()
 * 返回 1），所有演示程序串行复用空间 0，任务号也恒为 11（任务号是复用最小
 * 空闲号）。于是「(空间, 任务号)」不足以区分两次装载：
 *
 *   [pipe] 程序 exit(55) -> 记码 -> 下一轮 poll 释放空间
 *   mod 演示立刻抢到同一块空间，装模块、exit(3)
 *   [pipe] 的等待循环醒来读码 -> 读到 3（串口上就是 exit code 3）
 *
 * 台账 s_elf_info[space] 会被后来者整份覆盖，所以读数不能只看台账。每次成功
 * 装载分配一个单调加一的序号写进台账，退出时把 (序号, 空间, 任务号, 码) 追加
 * 到下面这张环形表里；读数按序号取，空间/任务号被复用都不影响判定。
 *
 * 表长 8：演示里同时在飞的装载不超过 2 个，留 4 倍余量。整表是静态 RAM，
 * 只在 ARKRTOS_USE_EXIT_CODE && ARKRTOS_USE_ELF 档存在。 */
#define ELF_RESULT_HIST   8u

typedef struct
{
    uint32 seq;      /* 实例序号；0 = 这条没用过 */
    uint32 space;
    int32  task;
    int32  code;
    uint32 by_signal; /* 1 = 被信号杀死（WIFSIGNALED），随 code 一起存 */
} elf_result_rec_t;

static elf_result_rec_t s_results[ELF_RESULT_HIST];
static uint32 s_result_next;                /* 环形表下一个写入位 */
static uint32 s_result_seq;                 /* 已发出去的最大序号（0 保留） */
static uint32 s_elf_seq[ELF_INST_MAX];      /* 每个空间当前实例的序号 */

/* 给刚装载成功的实例分配序号。调用方还没把台账写下去，所以这里只碰
 * s_result_seq/s_elf_seq 两张表，临界区保证两个空间并发装载时不重号。 */
static uint32 elf_result_new_instance(uint32 space)
{
    uint32 crit;
    uint32 seq;

    crit = ARKRTOS_ENTER_CRITICAL();
    s_result_seq++;
    if(s_result_seq == 0u)
    {
        s_result_seq = 1u;              /* 回绕也不能把 0 发出去 */
    }
    seq = s_result_seq;
    if(space < (uint32)ELF_INST_MAX)
    {
        s_elf_seq[space] = seq;
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    return seq;
}

/* 记一条退出结果：台账 + 环形表一起写。
 *
 * 跑在退出路径或轮询路径上，只记账：不睡眠、不调度、不碰用户内存。
 * 台账那份是给 arkrtos_elf_info_space()/arkrtos_elf_running_in() 这些老接口
 * 用的（它们只看得见「当前这一次」）；环形表那份是给 arkrtos_elf_result_info()
 * 用的，台账被下一次装载覆盖之后仍能取回这一次的码。 */
static void elf_result_record(uint32 space, int32 task_id, int32 code,
                              uint32 by_signal)
{
    uint32 crit;

    if((space >= (uint32)ELF_INST_MAX) || (task_id <= 0))
    {
        return;
    }

    crit = ARKRTOS_ENTER_CRITICAL();
    s_elf_info[space].exit_code      = code;
    s_elf_info[space].exit_code_set  = 1u;
    s_elf_info[space].exit_by_signal = (uint8)((by_signal != 0u) ? 1u : 0u);
    s_elf_info[space].seq            = s_elf_seq[space];
    s_elf_done_ms[space]            = arkrtos_kernel_get_time();
    s_results[s_result_next].seq    = s_elf_seq[space];
    s_results[s_result_next].space  = space;
    s_results[s_result_next].task   = task_id;
    s_results[s_result_next].code   = code;
    s_results[s_result_next].by_signal = (by_signal != 0u) ? 1u : 0u;
    s_result_next = (s_result_next + 1u) % ELF_RESULT_HIST;
    ARKRTOS_EXIT_CRITICAL(crit);
}
#endif /* ARKRTOS_USE_EXIT_CODE */

#if (ARKRTOS_USE_LINUX_FORK == 1)
/* 槽里记的任务号还属于「当初登记的那个实例」吗？
 *
 * 只比号不够：号会在任务槽复用，而 ELF 台账不看任务槽的现行 occupant。
 * 比代次（TCB 的 register 计数）才是身份。号越界同样按「不是它」处理，
 * 绝不去读别人的 TCB。 */
static uint32 elf_slot_owns(uint32 space, int32 id)
{
    if((id <= 0) || (id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }

    return (arkrtos_task_table[id - 1].generation == s_elf_gen[space]) ? 1u : 0u;
}
#endif

static int32 elf_slot_live(uint32 space)
{
    int32 id;

    if(space >= (uint32)ELF_INST_MAX)
    {
        return 0;
    }

    id = s_elf_task[space];
    if(id <= 0)
    {
        return 0;
    }

#if (ARKRTOS_USE_LINUX_FORK == 1)
    /* 号已经被别人拿走了：这一格属于一个早已退出的实例，直接释放。
     * 不去读那个号的现行 TCB —— 读到的是别人的状态，不是我们的。 */
    if(elf_slot_owns(space, id) == 0u)
    {
        s_elf_task[space] = 0;
        return 0;
    }
#endif

    if(arkrtos_task_table[id - 1].status == ARKRTOS_TASK_INVALID)
    {
#if (ARKRTOS_USE_LINUX_THREAD == 1)
        /* 组长先退了、同组线程还在跑：这个空间仍是活的，返回 1 让等待方继续等。
         *
         * 这里**不再按号回读 TCB**。组长的退出码在它退出那一刻已经由
         * arkrtos_thread_exit_code_internal() 当场交给 note_task_exit 落账了
         * （见 arkrtos_elf.h）；等到这里再按任务号去 TCB 读，读到的是占下
         * 这个号的后来者——实测整个演示里所有程序都复用任务号 11，pipe 的
         * 等待循环因此读到了模块的返回值 3。 */
        if(elf_other_live_in(space, id) != 0u)
        {
            return 1;
        }
#endif
        /* 任务已经死了：清槽位，让空间可以被下一次装载征用。
         *
         * 这里同样**不回读 TCB**。曾经在这里「趁 TCB 还没被复用先把码取走」，
         * 但本板只有一块空间、任务号又是复用最小空闲号，等待方两次 5 ms 轮询
         * 之间就足够让模块任务占下同一个 11 号并退出；那时 status 已经是
         * INVALID，读到的却是模块的 3，且被记进本实例的序号下（实测 q4：
         * seq=5 先记 55，随后同一 seq 又被记成 3，pipe 的读数变成 3）。
         * 退出码的唯一来源是退出路径的当场落账；没上报过的就保持
         * exit_code_set=0，读数回「(not reported)」，绝不编一个别人的码。 */
        s_elf_task[space] = 0;
        return 0;
    }

    return 1;
}

/* 挑空间专用的「这块空间还能不能给别人」：**只读，不消费**。
 *
 * 与 elf_slot_live() 的差别只有一条，但这条差别是实测出来的：
 * 退出码落账之后、调用方来领之前，这块空间不能算空。当初挑空间也走
 * elf_slot_live()，它读到「任务已死」就顺手把槽位清了，于是下一个装载
 * （mod 演示）立刻抢到同一块空间并 exit(3)，而等在原地的 pipe 演示醒来
 * 读到的已经是模块的 3（串口上是 "[pipe] finished after 20 ms, exit code 3"）。
 * 所以这里不消费：有码待领就是忙。
 *
 * 宽限期保证「调用方永远不来领」（比如 shell 里 exec 完就不管了）不会把
 * 空间永久占死 —— 过了 ELF_RESULT_GRACE_MS 就允许回收，代价是那次读数
 * 可能读不到（宁可读不到，也不能读到别人的）。 */
#define ELF_RESULT_GRACE_MS   2000u

static int32 elf_slot_busy(uint32 space)
{
    int32 id;

    if(space >= (uint32)ELF_INST_MAX)
    {
        return 0;
    }

    id = s_elf_task[space];
    if(id <= 0)
    {
        return 0;
    }

#if (ARKRTOS_USE_LINUX_FORK == 1)
    /* 同一台戏：号被复用说明这一格是旧实例的，空间不忙（见 elf_slot_live）。 */
    if(elf_slot_owns(space, id) == 0u)
    {
        return 0;
    }
#endif

    if(arkrtos_task_table[id - 1].status != ARKRTOS_TASK_INVALID)
    {
        return 1;                       /* 还在跑 */
    }

#if (ARKRTOS_USE_LINUX_THREAD == 1)
    if(elf_other_live_in(space, id) != 0u)
    {
        return 1;                       /* 组长退了，组里还有人 */
    }
#endif

#if (ARKRTOS_USE_EXIT_CODE == 1)
    if((s_elf_info[space].exit_code_set != 0u) &&
       ((uint32)(arkrtos_kernel_get_time() - s_elf_done_ms[space]) <
        (uint32)ELF_RESULT_GRACE_MS))
    {
        return 1;                       /* 结果还没被领走 */
    }
#endif

    return 0;
}

/* 可用空间数 = min(编译期台账长度, 端口真正提供的空间数)。板级把
 * ARKRTOS_PAGING_APPS_MAX 写大了而端口只有一块窗口时，按端口算，不猜。 */
static uint32 elf_space_capacity(void)
{
#if (ARKRTOS_USE_PAGING == 1)
    uint32 n = arkrtos_paging_space_count();

    return (n < (uint32)ELF_INST_MAX) ? n : (uint32)ELF_INST_MAX;
#else
    return 1u;
#endif
}

#if (ARKRTOS_USE_PAGING == 1)
/* 回收「已经没有活任务绑定」的空间帧（T132 帧池耗尽根因）。
 *
 * fork 出来的子进程退出后空间会变死，但帧只在「这个空间下一次被选中去装
 * 新程序」时才还（见 exec_space_env / elf_fork_common 里的 release）。板级
 * 有 4 个空间时，一次 flex 并发 3 个子进程会在池里留下死亡空间占着上千帧；
 * bison 再 fork 时池只剩 730 帧，子进程 execve 的 COW 复制与后续按需装载
 * 直接吃空池子 -> la_pg_cow_break 失败 -> 致命。
 * 因此在 fork/exec 要新空间之前，把所有没有活任务绑定的空间都还掉。
 * 退出码与台账不受影响：release 只动端口帧账本，s_elf_task/s_elf_info 原样，
 * 所以「等待退出码宽限期」里的空间也可以还帧（槽位不会被提前征用）。
 * 跳过 keep：fork 的父空间此刻正被使用（也必然被 task_live 判成活，双保险）。 */
static void elf_release_dead_spaces(uint32 keep)
{
    uint32 i;

    for(i = 0u; i < elf_space_capacity(); i++)
    {
        if(i == keep)
        {
            continue;
        }
        if(arkrtos_paging_space_task_live(i) != 0u)
        {
            continue;
        }
        (void)arkrtos_paging_space_release(i);
    }
}
#endif

/* ---------------------------------------------------------------- 内部 */

static int32 elf_read_exact(const char *path, uint8 *buf, uint32 len, uint32 off)
{
    uint32 got = 0u;
    int32 rc;

    if(len == 0u)
    {
        return ARKRTOS_ELF_OK;
    }

    rc = arkrtos_vfs_read_at(path, buf, len, off, &got);
    if(rc < 0)
    {
        /* 用户态只会看到 -ENOENT：这是 Linux 对「装载失败」的统一回答，
         * 具体原因（真没有 / fd 用满 / 读出错）在内核侧。 */
        return ARKRTOS_ELF_ERR_FS;
    }
    /* 短读 = 文件比程序头声明的短。这不是「容错一下」的场景：
     * 少读的字节会被当成上一个程序留下的数据执行。 */
    if(got != len)
    {
        return ARKRTOS_ELF_ERR_FS;
    }
    return ARKRTOS_ELF_OK;
}

#if (ARKRTOS_USE_PAGING == 1)
/* 往窗口里落字节必须「先装对空间、再落笔」，而且这两步之间**不许被切走**。
 *
 * 为什么不能像以前那样把窗口地址直接交给 VFS 读：拷贝期间可能被抢占，
 * 调度器切到别的 App 时会把这个 VA 重装成那个任务的帧，回来以后同一个 VA
 * 指的是别人的内存。所以数据先读进内核暂存（完全不碰窗口），装好空间之后
 * 再 memcpy 进去。
 *
 * 为什么「装好空间再 memcpy」也必须包在临界区里（2026-12-08，smp-sym 根因）：
 * App 窗口是**每核一份**的本核状态，调度器切到 App 时按目标任务重装它，
 * 但切回一个内核任务（装载者自己就是内核任务，`la_target_of_current()` 给
 * 出 space=NONE）时**不重装** —— 窗口就停在上一个 App 的空间上。于是
 * 「activate(space) 返回 0」到「memcpy」之间只要进过一次节拍抢占，字节
 * 就落进了别人的帧。实测（探针日志，不入库）：`activate space=1 rc=0` 之后
 * 插进来一条 `activate space=0`，接下来的 PGT3 读到 `spc=0`，镜像第一块
 * 4KB 写进空间 0 的帧；`elf_start_task` 之后次核取指读到 0 -> INE(0x0d)
 * 停机。所以临界区一直持到 memcpy 结束，期间本核不可能换窗口。
 *
 * 只关本核中断就够：窗口是本核 TLB 状态，别的核有自己的那一份。 */
#define ELF_COPY_CHUNK              (4096u)

/* 暂存必须**每核一份**。
 *
 * 单核上的推理（「read 与 memcpy 之间没有阻塞调用，不会被切走」）只在单核
 * 成立：另一个核可以同时在跑另一条装载路径，共用一份暂存就会把对方的 4KB
 * 拷进自己的窗口 —— 轻则短读（ERR_FS，用户态看到 -ENOENT），重则把别的
 * 程序的字节装进这个镜像里（静默错答案，比报错坏得多）。
 * 单核档 CPU_NUM == 1，尺寸与原来逐字节相同。 */
static uint8 s_elf_stage_cpu[ARKRTOS_CPU_NUM][ELF_COPY_CHUNK];

static int32 elf_copy_to_window(uint32 space, const char *path,
                                unsigned long va, uint32 len, uint32 off)
{
    uint32 done = 0u;
    uint32 cpu  = arkrtos_port_cpu_id();
    uint32 crit_ = 0u;
    uint8 *stage;

    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        cpu = 0u;               /* 核号读错不该变成越界写：收敛到核 0 */
    }
    stage = s_elf_stage_cpu[cpu];

    while(done < len)
    {
        uint32 n = len - done;
        int32 rc;

        if(n > (uint32)ELF_COPY_CHUNK)
        {
            n = (uint32)ELF_COPY_CHUNK;
        }

        rc = elf_read_exact(path, stage, n, off + done);
        if(rc != ARKRTOS_ELF_OK)
        {
            return rc;
        }

        /* 本核中断从这里关到 memcpy 之后：窗口与落笔必须是一个不可分的动作 */
        crit_ = ARKRTOS_ENTER_CRITICAL();

        {
            int32 arc_ = arkrtos_paging_space_activate(space);
            if(arc_ != 0)
            {
                /* 装不上就一个字节都不写：写进当前这个窗口就是把镜像送进
                 * 别人的帧（静默错答案），比报错坏得多。 */
                ARKRTOS_EXIT_CRITICAL(crit_);
                return ARKRTOS_ELF_ERR_WINDOW;
            }
            (void)arc_;
        }
        elf_memcpy((uint8 *)(unsigned long)(va + done), stage, n);
        arkrtos_port_paging_exec_keep(va + done, n);
        ARKRTOS_EXIT_CRITICAL(crit_);
        done += n;
    }

    return ARKRTOS_ELF_OK;
}

static void elf_zero_window(uint32 space, unsigned long va, uint32 len)
{
    if(len == 0u)
    {
        return;
    }

    /* 同 elf_copy_to_window：装空间与落笔之间不能被切走 */
    {
        uint32 crit_ = ARKRTOS_ENTER_CRITICAL();
        if(arkrtos_paging_space_activate(space) == 0)
        {
            elf_memzero((uint8 *)(unsigned long)va, len);
            arkrtos_port_paging_exec_keep(va, len);
        }
        ARKRTOS_EXIT_CRITICAL(crit_);
    }
}

/* execve 原地换镜像（T129）：fork 出来的子进程空间里还整包留着父进程的驻留页
 * （堆、匿名 mmap……）。新镜像只覆盖自己的段、栈与 upcall 区，剩下的旧页
 * 若原样留着，新程序 execve 之后从 brk/mmap 拿到的「零页」其实是旧程序的数据
 * —— 实测 xargs fork 后子进程 exec tree，ld.so 在 dl_main 断言
 * `_dl_rtld_map.l_prev->l_next == _dl_rtld_map.l_next` 上炸（exit 123）。
 * 所以在真正落笔之前先把可执行区（[win_base, stack_bottom)，含堆/mmap 区）里
 * 所有已驻留的页就地清零（arkrtos_port_paging_exec_clear，与 MAP_FIXED 同一套
 * 语义）：COW 共享的对先拷一份再清，父空间不受影响；不还帧，也不碰
 * [stack_bottom, argv_start) 的用户栈/trap 帧区。
 * T132：clone/vfork 子任务的 child_stack 可以落在可执行区里（trap 帧与内核
 * C 栈也在那里），port 会把当前内核栈活区那几页跳过并延迟到 trap 出口再清
 * （见 arkrtos_port.c 的延迟清零注释），不会把正跑着的内核栈抹成 0。
 * 不能用 arkrtos_paging_space_release：本 port 在「当前空间 + sp 在窗口内」时
 * 直接回 -3（execve 正跑在窗口里的内核栈上），那会是一次空操作。
 * 调用点必须放在校验（量镜像、判范围）之后、第一次写窗口之前：校验不过时旧
 * 镜像仍在窗口里，execve 仍按 Linux 语义可返回 ENOEXEC。 */
static void elf_reset_space(uint32 space, unsigned long win_base,
                            unsigned long stack_bottom)
{
    unsigned long len;

    /* discard 只作用于端口记账的当前空间：execve 跑在目标空间自己身上。 */
    if(space != arkrtos_paging_space_current())
    {
        return;
    }
    if((stack_bottom <= win_base) || ((win_base & 0xFFFul) != 0ul))
    {
        return;
    }
    len = (stack_bottom - win_base) & ~0xFFFul;
    if(len == 0ul)
    {
        return;
    }
    (void)arkrtos_port_paging_exec_clear(win_base, len);
}
#endif /* ARKRTOS_USE_PAGING */


#if (ARKRTOS_USE_EXEC_SIGN == 1)
/* 尾部 32 字节签名 tag：tag 覆盖 [0, size-32)。
 * ELF 装载只按 p_offset 读段，尾部这 32 字节永远不参与装载；但它们必须在
 * 这里被"读过并按 MAC 核过"——否则一个改过的程序照样能起跑。 */
static int32 elf_verify_signature(const char *path)
{
    uint8  tag[ARKRTOS_SIGN_LEN];
    /* 128-byte chunks instead of 512: the verifier is inlined into
     * elf_load, so this buffer is part of the loader frame on the
     * shell task's 8 KB stack.  Same bytes hashed, more read calls. */
    uint8  buf[128];
    uint32 size = 0u;
    uint32 body;
    uint32 off = 0u;
    int32  rc;

    rc = arkrtos_vfs_size(path, &size);
    if(rc < 0)
    {
        return ARKRTOS_ELF_ERR_FS;
    }
    if(size <= (uint32)ARKRTOS_SIGN_LEN)
    {
        /* 比 tag 还短：不可能既装得下 tag 又装得下 ELF。只能说"没有签名"。 */
        return ARKRTOS_ELF_ERR_SIGN;
    }
    body = size - (uint32)ARKRTOS_SIGN_LEN;

    rc = elf_read_exact(path, tag, (uint32)ARKRTOS_SIGN_LEN, body);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }

    arkrtos_sign_payload_begin();
    while(off < body)
    {
        uint32 n = body - off;

        if(n > (uint32)sizeof(buf))
        {
            n = (uint32)sizeof(buf);
        }
        rc = elf_read_exact(path, buf, n, off);
        if(rc != ARKRTOS_ELF_OK)
        {
            return rc;
        }
        arkrtos_sign_payload_update(buf, n);
        off += n;
    }
    if(arkrtos_sign_payload_end(tag) != 0)
    {
        return ARKRTOS_ELF_ERR_SIGN;
    }
    return ARKRTOS_ELF_OK;
}
#endif /* ARKRTOS_USE_EXEC_SIGN */

/**
* @brief 校验 ELF 头，把 entry / phoff / phnum / phentsize 取出来
* @note  e_machine 单独返回 ERR_ARCH，是为了让「这是 x86 的 ELF」和
*        「这不是 ELF」在日志里能分开——两者的修法完全不同。
*/
static int32 elf_check_header(const uint8 *h, elf_word_t *p_entry,
                              elf_word_t *p_phoff, uint16 *p_phnum,
                              uint16 *p_phentsize, uint16 *p_type)
{
    uint16 type;

    if((h[0] != 0x7Fu) || (h[1] != 'E') || (h[2] != 'L') || (h[3] != 'F'))
    {
        return ARKRTOS_ELF_ERR_FORMAT;
    }
    if((h[4] != ELF_EI_CLASS_OK) || (h[5] != ELF_EI_DATA_LSB))
    {
        /* class 与本 port 的宽度不匹配：64 位 port 装 ELF32 会按 8 字节
         * 读字段，得到的是两个字段拼起来的垃圾 —— 必须在写任何字节之前拒。 */
        return ARKRTOS_ELF_ERR_FORMAT;
    }
    if(elf_rd16(h + 18) != (uint16)ARKRTOS_ELF_MACHINE)
    {
        return ARKRTOS_ELF_ERR_ARCH;
    }

    /* ET_EXEC 与 ET_DYN 都收：前者是固定地址可执行文件，后者是被装载到
     * 选定基址的 PIE / 共享库。PT_INTERP 的存在与否由调用方单独判，
     * 这里不做"看到 dyn 就拒绝"的事。 */
    type = elf_rd16(h + 16);
    if((type != (uint16)ELF_TYPE_EXEC) && (type != (uint16)ELF_TYPE_DYN))
    {
        /* ET_REL（目标文件）与 ET_CORE 没有可执行入口，混进来只能得到
         * 一堆指向 0 的调用。 */
        return ARKRTOS_ELF_ERR_FORMAT;
    }

    *p_entry     = elf_rdword(h + ELF_EH_ENTRY);
    *p_phoff     = elf_rdword(h + ELF_EH_PHOFF);
    *p_phentsize = elf_rd16(h + ELF_EH_PHENTSIZE);
    *p_phnum     = elf_rd16(h + ELF_EH_PHNUM);
    *p_type      = type;

    if((*p_phentsize != (uint16)ELF_PHDR_SIZE) ||
       (*p_phnum == 0u) || (*p_phnum > (uint16)ARKRTOS_ELF_MAX_PHNUM))
    {
        return ARKRTOS_ELF_ERR_FORMAT;
    }
    return ARKRTOS_ELF_OK;
}

/**
* @brief 把 argv 铺成 Linux 的形状，返回初始 sp
* @details 布局（地址从高到低）：
*            字符串区（argv[i] 的字节）
*            NULL(envp)、NULL(argv 结束)、argv[argc-1..0]、argc  <- sp
*          字符串从窗口顶端往下写，数组紧贴在 argv_start 之上。
* @return 0 = 成功（*p_sp 有效）；否则为负错误码
*/

/* ------------------------------------------------------------ 镜像 */

#if (ARKRTOS_USE_ELF_TLS == 1)
/* 量到的静态 TLS 模板尺寸（只在 elf_measure_image 这一族里用）。 */
typedef struct
{
    unsigned long va;      /* 模板装入地址 = PT_TLS p_vaddr + bias */
    uint32        filesz;  /* 模板字节数（tdata） */
    uint32        memsz;   /* 块总大小（tdata + tbss） */
    uint32        align;   /* 段声明的对齐 */
} elf_tls_t;
#endif

#if (ARKRTOS_USE_ELF_TLS == 1)
/* PT_TLS 的四个字段语义与 PT_LOAD 不同：p_filesz 是模板字节数、
 * p_memsz 是含 tbss 的整块大小。它**不一定**被某个 PT_LOAD 盖住
 * （夹具里 .tbss 就在最后一个 LOAD 之外），所以尺寸判据要自己做，
 * 并且要把 hi 推到 TLS 块末尾，否则区间判据放过的是一段没有
 * 落位的地址。 */
static int32 elf_measure_tls(const uint8 *phdr, unsigned long bias,
                             elf_word_t p_vaddr, elf_word_t p_filesz,
                             elf_word_t p_memsz,
                             unsigned long *p_hi, elf_tls_t *p_tls)
{
    elf_word_t p_align;
    unsigned long tls_va;
    uint32 t;
    uint32 tf;

    if(p_filesz > p_memsz)
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    if(p_vaddr > (~0UL - bias))
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    /* p_align 必须是 0/1 或 2 的幂，且 p_vaddr 真的对齐：错位的 TLS
     * 块读出来的是别人的字节，而 AP 不会当场报错。 */
    p_align = elf_rdword(phdr + ELF_PH_ALIGN);
    t = (uint32)p_align;
    if(t > 1u)
    {
        if((t & (t - 1u)) != 0u)
        {
            return ARKRTOS_ELF_ERR_LAYOUT;
        }
        if(((bias + p_vaddr) & (t - 1u)) != 0u)
        {
            return ARKRTOS_ELF_ERR_LAYOUT;
        }
    }
    if(p_tls->memsz != 0u)
    {
        /* ELF 只允许一个 PT_TLS；两个就是格式错误，不能挑一个用。
         * （调用方进来前把 tls 四个字段清零，所以这里读到非 0 就是"已经
         * 见过一个"。） */
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    tls_va = bias + p_vaddr;
    if(p_memsz > (~0UL - tls_va))
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    tf = (uint32)p_filesz;
    p_tls->va     = tls_va;
    p_tls->filesz = tf;
    p_tls->memsz  = (uint32)p_memsz;
    p_tls->align  = t;
    if((tls_va + p_tls->memsz) > *p_hi)
    {
        *p_hi = tls_va + p_tls->memsz;
    }
    return ARKRTOS_ELF_OK;
}
#endif

/* 一个 PT_LOAD 段：算出 [a0, a1)，收窄 lo/hi，判 phdr 是否落在这段的
 * file range 里（AT_PHDR 只有这时才有对应内存），然后计一段。 */
static int32 elf_measure_load(unsigned long bias, elf_word_t p_offset,
                              elf_word_t p_vaddr, elf_word_t p_filesz,
                              elf_word_t p_memsz,
                              uint32 ph_begin, uint32 ph_end,
                              unsigned long *p_lo, unsigned long *p_hi,
                              unsigned long *p_phdr_va, uint32 *p_segs)
{
    unsigned long a0;
    unsigned long a1;

    if(p_filesz > p_memsz)
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    /* 用减法写判据，不用 a0 + memsz：地址类型在多宽都不会回绕。
     * 这里退掉了原先的「p_vaddr 超过 32 位就拒绝」——真实发行版二进制
     * 的装入地址就是 0x120000000 这一档，那一条正是把它们全挡在门外
     * 的判据。32 位 port 上 ~0UL 就是 0xFFFFFFFF，行为逐位不变。 */
    if(p_vaddr > (~0UL - bias))
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    a0 = bias + p_vaddr;
    if(p_memsz > (~0UL - a0))
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    a1 = a0 + p_memsz;

    if(a0 < *p_lo)
    {
        *p_lo = a0;
    }
    if(a1 > *p_hi)
    {
        *p_hi = a1;
    }

    /* phdr 必须在某一段的 file range 里，AT_PHDR 才有对应内存。 */
    if((ph_begin >= (uint32)p_offset) &&
       (ph_end <= ((uint32)p_offset + (uint32)p_filesz)))
    {
        *p_phdr_va = a0 + (ph_begin - (uint32)p_offset);
    }
    (*p_segs)++;
    return ARKRTOS_ELF_OK;
}

/**
* @brief 量一遍段表：装载会落在哪一段地址上
* @param bias  ET_DYN 的装载基址；ET_EXEC 传 0（vaddr 本身已经是绝对地址）
* @details 这里只读不写，所以任何不合法都能在"写坏字节之前"拒绝。
*          同时算出程序头表在内存里的地址（AT_PHDR 要它）：只有 phdr 真的
*          被某个 PT_LOAD 的 file range 盖住，这个地址才存在；否则留 0，
*          由调用方决定是拒绝还是不给 AT_PHDR。
*/
static int32 elf_measure_image(const char *path, elf_word_t phoff,
                               uint16 phnum, uint16 phentsize,
                               elf_word_t entry, unsigned long bias,
                               elf_image_t *p_img)
{
    uint8 phdr[ELF_PHDR_SIZE];
    unsigned long lo = ~0UL;
    unsigned long hi = 0u;
    uint32 segs = 0u;
    unsigned long phdr_va = 0u;
    uint32 ph_begin = (uint32)phoff;
    uint32 ph_end;
    uint32 i;
#if (ARKRTOS_USE_ELF_TLS == 1)
    elf_tls_t tls;
#endif
    int32 rc;

    if(phnum == 0u)
    {
        return ARKRTOS_ELF_ERR_FORMAT;
    }
    ph_end = ph_begin + ((uint32)phnum * (uint32)phentsize);

#if (ARKRTOS_USE_ELF_TLS == 1)
    tls.va     = 0u;
    tls.filesz = 0u;
    tls.memsz  = 0u;
    tls.align  = 0u;
#endif

    for(i = 0u; i < (uint32)phnum; i++)
    {
        elf_word_t p_type;
        elf_word_t p_offset;
        elf_word_t p_vaddr;
        elf_word_t p_filesz;
        elf_word_t p_memsz;

        rc = elf_read_exact(path, phdr, ELF_PHDR_SIZE,
                            (uint32)phoff + (i * (uint32)phentsize));
        if(rc != ARKRTOS_ELF_OK)
        {
            return rc;
        }
        p_type   = (elf_word_t)elf_rd32(phdr + 0);
        p_offset = elf_rdword(phdr + ELF_PH_OFFSET);
        p_vaddr  = elf_rdword(phdr + ELF_PH_VADDR);
        p_filesz = elf_rdword(phdr + ELF_PH_FILESZ);
        p_memsz  = elf_rdword(phdr + ELF_PH_MEMSZ);

#if (ARKRTOS_USE_ELF_TLS == 1)
        if(p_type == (elf_word_t)ELF_PT_TLS)
        {
            rc = elf_measure_tls(phdr, bias, p_vaddr, p_filesz, p_memsz,
                                 &hi, &tls);
            if(rc != ARKRTOS_ELF_OK)
            {
                return rc;
            }
            continue;
        }
#endif

        if(p_type != (unsigned long)ELF_PT_LOAD)
        {
            continue;
        }
        rc = elf_measure_load(bias, p_offset, p_vaddr, p_filesz, p_memsz,
                              ph_begin, ph_end, &lo, &hi, &phdr_va, &segs);
        if(rc != ARKRTOS_ELF_OK)
        {
            return rc;
        }
    }

    if((segs == 0u) || (hi <= lo))
    {
        return ARKRTOS_ELF_ERR_FORMAT;
    }

#if (ARKRTOS_USE_ELF_TLS == 1)
    p_img->tls_va     = tls.va;
    p_img->tls_filesz = tls.filesz;
    p_img->tls_memsz  = tls.memsz;
    p_img->tls_align  = tls.align;
#endif

    p_img->lo        = lo;
    p_img->hi        = hi;
    p_img->entry     = bias + entry;
    p_img->phdr      = phdr_va;
    p_img->segs      = segs;
    p_img->phnum     = phnum;
    p_img->phentsize = phentsize;
    return ARKRTOS_ELF_OK;
}

/** @brief 镜像必须整段落在 [lo_limit, hi_limit) 里（含端点判据用减法写） */
static int32 elf_check_range(const elf_image_t *p_img, unsigned long lo_limit,
                             unsigned long hi_limit)
{
    if((p_img->lo < lo_limit) || (p_img->hi > hi_limit))
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    return ARKRTOS_ELF_OK;
}

#if (ARKRTOS_USE_ELF_TLS == 1)
#define ELF_TLS_SPAN_MAX    (8u)

/** @brief 一段「文件真的带着字节」的地址区间 [lo, hi) */
typedef struct
{
    unsigned long lo;
    unsigned long hi;
} elf_span_t;

/**
* @brief 收集 PT_LOAD 里「文件背书」的那部分地址区间
* @return 区间条数（>=0）；读段表失败或条数超过 ELF_TLS_SPAN_MAX 时返回 -1
* @details 「这段字节镜像里已经有了吗」只能按 p_filesz 判，**不能按 p_memsz**：
*          .tbss 是 NOBITS，它在运行地址上会与后面的 .init_array/.data 重叠
*          （真实 glibc 静态二进制实测：.tbss 0x120083638+0x50 与 .init_array
*          同地址）。按 p_memsz 清零就是把构造表抹成 0，程序随后从空指针
*          call 出去 —— 那正是 2026-11-20 那条 PPI(pc=0) 死循环的根因。
*/
static int32 elf_load_file_spans(const char *path, elf_word_t phoff,
                                 uint16 phnum, uint16 phentsize,
                                 unsigned long bias, elf_span_t *spans,
                                 uint32 cap)
{
    uint8 phdr[ELF_PHDR_SIZE];
    uint32 n = 0u;
    uint32 i;

    for(i = 0u; i < (uint32)phnum; i++)
    {
        elf_word_t p_type;
        elf_word_t p_vaddr;
        elf_word_t p_filesz;

        if(elf_read_exact(path, phdr, ELF_PHDR_SIZE,
                          (uint32)phoff + (i * (uint32)phentsize))
           != ARKRTOS_ELF_OK)
        {
            return -1;
        }
        p_type = (elf_word_t)elf_rd32(phdr + 0);
        if(p_type != (unsigned long)ELF_PT_LOAD)
        {
            continue;
        }
        p_vaddr  = elf_rdword(phdr + ELF_PH_VADDR);
        p_filesz = elf_rdword(phdr + ELF_PH_FILESZ);
        if(p_filesz == 0ul)
        {
            continue;
        }
        if(n >= cap)
        {
            return -1;
        }
        spans[n].lo = bias + p_vaddr;
        spans[n].hi = spans[n].lo + p_filesz;
        n++;
    }

    return (int32)n;
}

/**
* @brief 写（或清零）一段 TLS 字节，跳过镜像里已经文件背书的部分
* @param zero     1 = 清零；0 = 从文件 file_off 处拷 len 字节
* @param p_wrote  真写了至少一个字节就置 1（调用方据此决定要不要预置 TP）
* @details TLS 段可能**半覆盖**：.tdata 在被 LOAD 背书的区段里（那几字节
*          本来就等于文件内容，重抄一遍是空操作），.tbss 落在最后一个 LOAD
*          之后（夹具就是这种形态）。所以按「有没有被某个 LOAD 的 file range
*          盖住」逐段切，被盖住的直接跳过。
*/
static int32 elf_write_tls_piece(const char *path, uint32 space,
                                 const elf_span_t *spans, uint32 n,
                                 unsigned long va, uint32 len, uint32 file_off,
                                 uint32 zero, uint32 *p_wrote)
{
    unsigned long a = va;
    unsigned long b = va + (unsigned long)len;
    int32 rc = ARKRTOS_ELF_OK;

    (void)space;
    while(a < b)
    {
        uint32 i;
        uint32 covered = 0u;
        unsigned long stop = b;

        for(i = 0u; i < n; i++)
        {
            if((a >= spans[i].lo) && (a < spans[i].hi))
            {
                a = (spans[i].hi < b) ? spans[i].hi : b;
                covered = 1u;
                break;
            }
            if((spans[i].lo > a) && (spans[i].lo < stop))
            {
                stop = spans[i].lo;
            }
        }
        if(covered != 0u)
        {
            continue;
        }
        if(zero != 0u)
        {
#if (ARKRTOS_USE_PAGING == 1)
            elf_zero_window(space, a, (uint32)(stop - a));
#else
            elf_memzero((uint8 *)(unsigned long)a, (uint32)(stop - a));
#endif
        }
        else
        {
#if (ARKRTOS_USE_PAGING == 1)
            rc = elf_copy_to_window(space, path, a, (uint32)(stop - a),
                                    file_off + (uint32)(a - va));
#else
            rc = elf_read_exact(path, (uint8 *)(unsigned long)a,
                                (uint32)(stop - a),
                                file_off + (uint32)(a - va));
#endif
            if(rc != ARKRTOS_ELF_OK)
            {
                return rc;
            }
        }
        *p_wrote = 1u;
        a = stop;
    }

    return ARKRTOS_ELF_OK;
}

/**
* @brief 把 PT_TLS 模板里「镜像还没有」的那部分铺进窗口
* @details 语义从「整块照抄 + 整块清零」收紧成「只补缺口」：
*          一个字节如果已经被某个 PT_LOAD 的 file range 背书，就**一个字节
*          都不动** —— 镜像里那份就是文件里那份。只有落在背书范围之外的
*          部分（典型是最后一个 LOAD 之后的 .tbss）才清零/补数据。
*          这样处理的原因是一条实测：真实 glibc 静态二进制的 .tbss 与
*          .init_array 同地址（.tbss 是 NOBITS，文件里那个位置放的是
*          .init_array 的字节），旧实现按 p_memsz 清零会把构造表抹成 0，
*          程序在 __libc_csu_init 里 call 空指针，PLV3 取指 0x0 无限 PPI。
* @param p_placed 出参：真往窗口写过字节置 1。**只有置 1 时才允许给任务
*          预置 TP** —— 全程被镜像覆盖意味着那个地址上躺的是别的数据，
*          TLS 块由程序自己的 C 运行时去建（glibc 就是这么干的）。
* @return ARKRTOS_ELF_OK / 负错误码（读文件失败时原样透出）
*/
static int32 elf_write_tls(const char *path, uint32 space, elf_word_t phoff,
                           uint16 phnum, uint16 phentsize, unsigned long bias,
                           uint32 *p_placed)
{
    uint8 phdr[ELF_PHDR_SIZE];
    elf_span_t spans[ELF_TLS_SPAN_MAX];
    int32 nspan;
    uint32 i;
    int32 rc;

    if(p_placed != 0)
    {
        *p_placed = 0u;
    }

    nspan = elf_load_file_spans(path, phoff, phnum, phentsize, bias,
                                spans, (uint32)ELF_TLS_SPAN_MAX);
    if(nspan < 0)
    {
        /* 段表判不清就一个字节都不动：宁可 TLS 不生效，也不抹掉镜像内容。 */
        return ARKRTOS_ELF_OK;
    }

    for(i = 0u; i < (uint32)phnum; i++)
    {
        elf_word_t p_type;
        elf_word_t p_offset;
        elf_word_t p_vaddr;
        elf_word_t p_filesz;
        elf_word_t p_memsz;
        uint8 *dst;
        unsigned long va;

        rc = elf_read_exact(path, phdr, ELF_PHDR_SIZE,
                            (uint32)phoff + (i * (uint32)phentsize));
        if(rc != ARKRTOS_ELF_OK)
        {
            return rc;
        }
        p_type = (elf_word_t)elf_rd32(phdr + 0);
        if(p_type != (elf_word_t)ELF_PT_TLS)
        {
            continue;
        }

        p_offset = elf_rdword(phdr + ELF_PH_OFFSET);
        p_vaddr  = elf_rdword(phdr + ELF_PH_VADDR);
        p_filesz = elf_rdword(phdr + ELF_PH_FILESZ);
        p_memsz  = elf_rdword(phdr + ELF_PH_MEMSZ);
        va       = bias + p_vaddr;
        dst      = (uint8 *)(unsigned long)va;
        (void)dst;   /* 分页档统一走 elf_*_window()，这里只给非分页档留指针 */

        if(p_filesz != 0ul)
        {
            rc = elf_write_tls_piece(path, space, spans, (uint32)nspan, va,
                                     (uint32)p_filesz, (uint32)p_offset, 0u,
                                     p_placed);
            if(rc != ARKRTOS_ELF_OK)
            {
                return rc;
            }
        }
        if(p_memsz > p_filesz)
        {
            rc = elf_write_tls_piece(path, space, spans, (uint32)nspan,
                                     va + (uint32)p_filesz,
                                     (uint32)(p_memsz - p_filesz), 0u, 1u,
                                     p_placed);
            if(rc != ARKRTOS_ELF_OK)
            {
                return rc;
            }
        }
        return ARKRTOS_ELF_OK;
    }

    return ARKRTOS_ELF_OK;
}
#endif /* ARKRTOS_USE_ELF_TLS */

/* 第二遍：真写。先 filesz 拷数据，再 memsz-filesz 清零（BSS）。
 * 顺序不能反：清零写在拷贝之前会被后面的数据覆盖，写在之后才是对的。 */
static int32 elf_write_image(const char *path, uint32 space, elf_word_t phoff,
                             uint16 phnum, uint16 phentsize, unsigned long bias,
                             uint32 *p_bytes, uint32 *p_tls_placed)
{
    uint8 phdr[ELF_PHDR_SIZE];
    uint32 bytes = 0u;

    if(p_tls_placed != 0)
    {
        *p_tls_placed = 0u;
    }
    uint32 i;
    int32 rc;

    for(i = 0u; i < (uint32)phnum; i++)
    {
        elf_word_t p_type;
        elf_word_t p_offset;
        elf_word_t p_vaddr;
        elf_word_t p_filesz;
        elf_word_t p_memsz;
        unsigned long va;
        uint8 *dst;

        rc = elf_read_exact(path, phdr, ELF_PHDR_SIZE,
                            (uint32)phoff + (i * (uint32)phentsize));
        if(rc != ARKRTOS_ELF_OK)
        {
            return rc;
        }

        p_type = (elf_word_t)elf_rd32(phdr + 0);
        if(p_type != (unsigned long)ELF_PT_LOAD)
        {
            continue;
        }
        p_offset = elf_rdword(phdr + ELF_PH_OFFSET);
        p_vaddr  = elf_rdword(phdr + ELF_PH_VADDR);
        p_filesz = elf_rdword(phdr + ELF_PH_FILESZ);
        p_memsz  = elf_rdword(phdr + ELF_PH_MEMSZ);
        va       = bias + p_vaddr;
        dst      = (uint8 *)(unsigned long)va;
#if (ARKRTOS_USE_PAGING == 1)
        (void)dst;   /* 分页档不直接用窗口指针：统一走 elf_copy_to_window() */
#else
    (void)space;    /* 无分页档：落点就是窗口 VA，不需要帧号 */
#endif

        if(p_filesz > 0ul)
        {
#if (ARKRTOS_USE_PAGING == 1)
            /* 这一段必须落在 space 的那块帧里：elf_copy_to_window() 每写
             * 4 KB 之前重装一次空间，抢占把窗口换走也不会写错帧。 */
            rc = elf_copy_to_window(space, path, va,
                                    (uint32)p_filesz, (uint32)p_offset);
#else
            rc = elf_read_exact(path, dst, (uint32)p_filesz, (uint32)p_offset);
#endif
            if(rc != ARKRTOS_ELF_OK)
            {
                return rc;
            }
            bytes += (uint32)p_filesz;
        }
        if(p_memsz > p_filesz)
        {
#if (ARKRTOS_USE_PAGING == 1)
            elf_zero_window(space, va + (uint32)p_filesz,
                            (uint32)(p_memsz - p_filesz));
#else
            elf_memzero(dst + p_filesz, (uint32)(p_memsz - p_filesz));
#endif
        }
    }

#if (ARKRTOS_USE_ELF_TLS == 1)
    /* 段写完之后再铺 TLS：.tbss 可能在最后一个 LOAD 之外，必须先有段
     * 内容摆好，再往它后面写零，否则「先清零再贴段」两个顺序都会被
     * 后面的动作覆盖掉。 */
    rc = elf_write_tls(path, space, phoff, phnum, phentsize, bias,
                       p_tls_placed);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
#endif

    *p_bytes = bytes;
    return ARKRTOS_ELF_OK;
}

/**
* @brief 找 PT_INTERP，并把解释器路径拷出来
* @return 1 = 有解释器（out 里是路径）；0 = 静态 ELF；负值 = 路径不合法
* @details 路径按 Linux 约定是"文件里的字符串"，以 NUL 结尾。这里不信文件
*          的 NUL：读到 p_filesz 个字节后强制补一个，超长直接拒绝——把
*          截断的路径当成"另一个文件"去装是最难查的静默失败。
*/
static int32 elf_find_interp(const char *path, elf_word_t phoff, uint16 phnum,
                             uint16 phentsize, char *out, uint32 cap)
{
    uint8 phdr[ELF_PHDR_SIZE];
    uint32 i;

    for(i = 0u; i < (uint32)phnum; i++)
    {
        elf_word_t p_type;
        elf_word_t p_offset;
        elf_word_t p_filesz;
        int32 rc;

        rc = elf_read_exact(path, phdr, ELF_PHDR_SIZE,
                            (uint32)phoff + (i * (uint32)phentsize));
        if(rc != ARKRTOS_ELF_OK)
        {
            return rc;
        }
        p_type = (elf_word_t)elf_rd32(phdr + 0);
        if(p_type != (unsigned long)ELF_PT_INTERP)
        {
            continue;
        }
        p_offset = elf_rdword(phdr + ELF_PH_OFFSET);
        p_filesz = elf_rdword(phdr + ELF_PH_FILESZ);
        if((cap < 2u) || (p_filesz < 2ul) ||
           (p_filesz > (elf_word_t)(cap - 1u)) ||
           ((uint32)p_filesz > 0x00FFFFFFu))
        {
            return ARKRTOS_ELF_ERR_INTERP;
        }
        rc = elf_read_exact(path, (uint8 *)out, (uint32)p_filesz,
                            (uint32)p_offset);
        if(rc != ARKRTOS_ELF_OK)
        {
            return rc;
        }
        out[(uint32)p_filesz - 1u] = '\0';
        return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- 弱随机 */
/* AT_RANDOM 要 16 字节。这里没有硬件熵源，也**不声称**密码学安全：
 * glibc 只用它做栈保护 canary 与哈希种子；如果每次启动都相同，canary
 * 就退化成常量，等于没有保护。所以至少混进启动后已经过去的 tick 与一个
 * 自增计数，让两次启动、两次 exec 不产生同一串。
 *
 * 边界写死：这是**弱随机**（可预测）。要真随机必须由板级接熵源，
 * 那属于新特性，不在这里假装。 */
static uint32 s_elf_rand_seq = 0u;

static void elf_fill_random(uint8 *out, uint32 n)
{
    uint32 x = (uint32)(unsigned long)out ^ arkrtos_kernel_tick ^ 0x9E3779B9u;
    uint32 i;

    s_elf_rand_seq++;
    x ^= s_elf_rand_seq * 0x85EBCA6Bu;
    for(i = 0u; i < n; i++)
    {
        /* xorshift32：只求「两次不一样」，不求「猜不到」。 */
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        out[i] = (uint8)(x >> 24);
    }
}

static void elf_aux_add(elf_aux_t *aux, uint32 *p_n, uint32 type,
                        unsigned long value)
{
    if(*p_n < (uint32)ARKRTOS_ELF_AUX_MAX)
    {
        aux[*p_n].type  = type;
        aux[*p_n].value = value;
        (*p_n)++;
    }
}

/**
* @brief 把 argv 与 auxv 铺成 Linux 的形状，返回初始 sp
* @details 布局（地址从高到低）：
*            字符串区（argv[i] 的字节）
*            AT_NULL 的 0/0、auxv 键值对、NULL(envp)、NULL(argv 结束)、
*            argv[argc-1..0]、argc  <- sp
*          字符串从窗口顶端往下写，数组紧贴在 argv_start 之上。
* @return 0 = 成功（*p_sp / *p_execfn 有效）；否则为负错误码
*/
static int32 elf_build_stack(unsigned long win_top, unsigned long argv_start,
                             int32 argc, const char *const argv[],
                             int32 envn, const char *const envp[],
                             elf_aux_t *aux, uint32 auxn,
                             unsigned long *p_sp, unsigned long *p_execfn)
{
    unsigned long str_low = win_top;
    unsigned long addrs[ARKRTOS_ELF_MAX_ARGS];
    unsigned long env_addrs[ARKRTOS_ELF_MAX_ENVS];
    uint32 array_bytes;
    uint32 i;
    uint8 *p_array;
    uint32 slot = 0u;
    unsigned long rand_lo = 0ul;

    /* 先放字符串，并把每个字符串的最终地址记下来。
     * 不能事后用「win_top 减长度累加」重算：8 字节对齐会额外下移，
     * 重算出的地址与真正写入的位置差几个字节，程序读到的 argv[i]
     * 就是别人字符串的后半截。 */
    for(i = 0u; i < (uint32)argc; i++)
    {
        uint32 n = elf_strlen(argv[i]);

        if(n >= ARKRTOS_ELF_MAX_ARG_LEN)
        {
            return ARKRTOS_ELF_ERR_PARAM;
        }
        str_low -= (n + 1u);
        str_low &= ~0x7UL;   /* 必须是 64 位掩码：~0x7u 是 uint32，
                                 * & 到 unsigned long 上会把高 32 位清零 */
        elf_memcpy((uint8 *)(unsigned long)str_low, (const uint8 *)argv[i], n + 1u);
        addrs[i] = str_low;
    }

    /* 环境变量：与 argv 逐字节同一套放置规则（NUL 结尾、8 字节对齐），放在
     * argv 字符串之下。envn == 0 时这一段一个字节都不写。 */
    for(i = 0u; i < (uint32)envn; i++)
    {
        uint32 n = elf_strlen(envp[i]);

        if(n >= ARKRTOS_ELF_MAX_ENV_LEN)
        {
            return ARKRTOS_ELF_ERR_PARAM;
        }
        str_low -= (n + 1u);
        str_low &= ~0x7UL;
        elf_memcpy((uint8 *)(unsigned long)str_low, (const uint8 *)envp[i],
                   n + 1u);
        env_addrs[i] = str_low;
    }

    /* AT_RANDOM 的 16 字节：字符串之下、数组之上，16 字节对齐。
     * 不铺它的话 glibc 的 __libc_start_main 会把 NULL 当 _dl_random，
     * 紧接着 ld.bu [NULL+1] 就是 PPI（2026-11-20 QEMU LA64 实测
     * badv=0x1 era=0x120000d18）。 */
    str_low -= (unsigned long)ELF_AT_RANDOM_BYTES;
    str_low &= ~0xFUL;
    rand_lo = str_low;
    elf_fill_random((uint8 *)(unsigned long)rand_lo,
                    (uint32)ELF_AT_RANDOM_BYTES);

    /* 数组：argc + argv[argc] + argv 结束 + envp[envn] + envp 结束 +
     * auxv(2*auxn) + AT_NULL(2)。按本 class 的字宽算。 */
    array_bytes = (uint32)ELF_WORD_SIZE *
                  ((uint32)argc + (uint32)envn + 5u + (2u * auxn));
    if((argv_start + array_bytes) > str_low)
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }

    p_array = (uint8 *)(unsigned long)argv_start;
    elf_wrword(p_array, (elf_word_t)(uint32)argc);
    for(i = 0u; i < (uint32)argc; i++)
    {
        elf_wrword(p_array + ELF_WORD_SIZE + ((uint32)ELF_WORD_SIZE * i),
                   (elf_word_t)addrs[i]);
    }
    slot = (uint32)argc + 1u;
    elf_wrword(p_array + (ELF_WORD_SIZE * slot), 0);            /* argv 结束 */
    slot++;
    for(i = 0u; i < (uint32)envn; i++)
    {
        elf_wrword(p_array + (ELF_WORD_SIZE * slot), (elf_word_t)env_addrs[i]);
        slot++;
    }
    elf_wrword(p_array + (ELF_WORD_SIZE * slot), 0);            /* envp 结束 */
    slot++;

    for(i = 0u; i < auxn; i++)
    {
        unsigned long v = aux[i].value;

        /* 两个值只有到这里才知道：随机区落在哪、argv[0] 的最终地址。
         * 调用方填 0 占位，这里按类型回填；其它项原样写。 */
        if(aux[i].type == (uint32)ELF_AT_RANDOM)
        {
            v = rand_lo;
        }
        else if(aux[i].type == (uint32)ELF_AT_EXECFN)
        {
            v = (argc > 0) ? addrs[0] : 0UL;
        }
        elf_wrword(p_array + (ELF_WORD_SIZE * slot), (elf_word_t)aux[i].type);
        elf_wrword(p_array + (ELF_WORD_SIZE * (slot + 1u)), (elf_word_t)v);
        slot += 2u;
    }
    elf_wrword(p_array + (ELF_WORD_SIZE * slot), 0);            /* AT_NULL */
    elf_wrword(p_array + (ELF_WORD_SIZE * (slot + 1u)), 0);

    *p_sp = argv_start;
    *p_execfn = (argc > 0) ? addrs[0] : 0UL;
    return ARKRTOS_ELF_OK;
}

/* ---------------------------------------------------------------- 对外 */

/* ---------------------------------------------- 装载的三个阶段 */

/* 第一遍：只校验。任何一段不合法都在**写坏字节之前**返回，
 * 否则一个坏镜像会留下半个程序，下一次装载读到的是混合内容。
 * 返回可见的 PT_LOAD 段数（0 段由调用方判成格式错误）。 */

/* 第二遍：真写。先 filesz 拷数据，再 memsz-filesz 清零（BSS）。
 * 顺序不能反：清零写在拷贝之前会被后面的数据覆盖，写在之后才是对的。 */

#if (ARKRTOS_USE_APP_QUOTA == 1)
/* ------------------------------------------------------------
 * SEC-G07：每 App 任务配额
 * @details 「App」的身份是装载时发的 owner 号，不是地址空间号 ——
 *          fork 出来的子进程各有自己的空间，但必须和父算在同一个额度里，
 *          否则一个 fork 炸弹换一个空间就绕过去了。线程同理（共用父空间，
 *          所以按空间计数碰巧也成立，但按 owner 计数才是一件事）。
 *          计数只数活任务：status == INVALID 的槽子已经被回收，额度必须
 *          立刻回来，否则「先起一批、退出、再起一批」会被误判成超限。
 * ------------------------------------------------------------ */
static uint32 s_elf_app_owner_next;

/** 发一个新的 App 身份（0 保留给"没有身份"） */
static uint32 elf_app_owner_new(void)
{
    s_elf_app_owner_next++;
    if(s_elf_app_owner_next == 0u)
    {
        s_elf_app_owner_next = 1u;
    }
    return s_elf_app_owner_next;
}

/** 这个 owner 名下的活任务数 */
static uint32 elf_app_task_count(uint32 owner)
{
    uint32 i;
    uint32 n = 0u;

    if(owner == 0u)
    {
        return 0u;
    }


    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if((arkrtos_task_table[i].status != ARKRTOS_TASK_INVALID) &&
           (arkrtos_task_table[i].app_owner == owner))
        {
            n++;
        }
    }
    return n;
}
#endif /* ARKRTOS_USE_APP_QUOTA == 1 */

/* 没有「指定首入用户 sp」能力的 port（RISC-V / Cortex-M / LA 各档）不提供
 * 这条符号：弱定义让那些构建照样链接，返回值告诉装载器「本 port 没记」，
 * 于是 port 自己那条首入规则（帧基址 / 用户页尾）原样生效。绝不返回 0
 * 假装记下 —— 那会让 loader 以为 argc 会落在 argv_start 上。 */
/* MinGW 的 weak 函数不可靠：只定义 weak 版本时调用被解析到地址 0（实测
 * 宿主 elf 测试 0xC0000005），所以宿主（_WIN32）退成普通强定义（返回值仍
 * 是 -1，语义不变）；交叉编译到目标时才用 weak 让 port 的强定义覆盖它。 */
#if defined(__GNUC__) && !defined(_WIN32)
#define ARK_ELF_PORT_WEAK   __attribute__((weak))
#else
#define ARK_ELF_PORT_WEAK
#endif
ARK_ELF_PORT_WEAK int32
arkrtos_port_set_boot_user_sp(int32 task_id, unsigned long sp)
{
    (void)task_id;
    (void)sp;
    return -1;
}

/* 第三阶段：注册任务、降权、写回窗口、绑帧，整段做成原子段。
 * 只在这一处做，是因为这四步之间被 tick 切走就会露出半配置状态
 * （5 连跑 2 败的间歇签名，见 §5.25）。返回任务 id 或负错误码。 */
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/**
* @brief 让新任务继承父任务的 CPU 亲和性（fork / clone / exec 的既有语义）
* @details 注册时 `arkrtos_task_register()` 已把该槽位的掩码复位成「全部核」
*          （槽位复用不许继承上一个任务的，见 `arkrtos_smp_sym_affinity_reset`）。
*          Linux 的契约是「子任务继承父任务的掩码、execve 保留掩码」，所以
*          这里再把父的那一份覆盖上去。
*
*          **必须在调用方的临界区里做**：`arkrtos_task_register()` 返回时新
*          任务已经挂进全局就绪集，一放出去另一颗核就可能把它取走；那时再改
*          掩码，读数上就成了「先跑在错的核上、下一拍再迁回来」。
* @param child_id   新任务号（1 起）
* @param parent_idx 父任务下标（0 起）；非法时保持「全部核」
*/
static void elf_inherit_affinity(int32 child_id, int32 parent_idx)
{
    if((child_id <= 0) || (child_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    (void)arkrtos_smp_sym_affinity_inherit(child_id - 1, parent_idx);
}
#endif

static int32 elf_start_task(elf_word_t entry, unsigned long stack_bottom,
                            uint32 stack_bytes, uint32 space, unsigned long tp,
                            unsigned long boot_sp,
                            arkrtos_elf_info_t *p_info)
{
    uint32 crit;
    int32 id;

    crit = ARKRTOS_ENTER_CRITICAL();
    /* 本段会改全局任务表、全局就绪集与任务的空间绑定，而 ELF 装载是在
     * **任务上下文**里跑的（不在异常里），ARKRTOS_ENTER_CRITICAL() 只关
     * 本核中断：对端的 tick 仍然能进内核、把刚注册的任务选走。对称档下
     * 这就是「任务已进就绪集、还没绑空间」那个间歇性停机（约 1/4 命中，
     * 见 sms_plan_prepare 的注释）。先关中断再拿跨核内核锁，两件事合起来
     * 才使「注册→降权→绑空间→落台账」对另一颗核不可见。
     *
     * 锁的位置在全段最外层（含提前返回的分支）：失败路径也不能把锁带走。 */
    ARKRTOS_SMP_KERNEL_LOCK();
    id = arkrtos_task_register((void (*)(void))(unsigned long)entry,
                               (uint32 *)(unsigned long)stack_bottom,
                               stack_bytes,
                               (uint8)ARKRTOS_ELF_TASK_PRIORITY, 0u);
    if(id <= 0)
    {
        ARKRTOS_SMP_KERNEL_UNLOCK();
        ARKRTOS_EXIT_CRITICAL(crit);
        return ARKRTOS_ELF_ERR_NOMEM;
    }

    /* 注册出来的任务默认是特权任务；ELF 程序必须降权，否则隔离为空。 */
    arkrtos_task_table[id - 1].is_priv = 0u;
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 继承**当前任务**的亲和性：新 App 可能由装载器/父进程 spawn 出来，
     * 与 Linux 的 fork+exec 一致（execve 保留掩码）。 */
    elf_inherit_affinity(id, (int32)arkrtos_current_task_id - 1);
#endif

    /* 把 loader 铺好的初始用户 sp（= argv 区起点，sp[0] 就是 argc）交给 port：
     * 有些 port 的异常帧固定在「任务栈顶 - 帧长」，按帧基址起跑会让程序读
     * 到帧里的 r0（= 0）而不是 argc。必须在离开临界区之前交接摆好 —— 任务
     * 此刻已经在就绪集里，晚一步它可能已用默认 sp 起跑。port 不支持时返回
     * -1，它自己的首入规则照常生效，这里不把它当错误。 */
    (void)arkrtos_port_set_boot_user_sp(id, boot_sp);

#if (ARKRTOS_USE_APP_QUOTA == 1)
    /* 一次装载 = 一个新的 App 身份；它的 fork 子进程与线程都继承这个号。 */
    arkrtos_task_table[id - 1].app_owner = elf_app_owner_new();
#endif

#if (ARKRTOS_USE_ELF_TLS == 1)
    /* TLS 块已经铺进窗口，但任务第一句代码就可能读 __thread 变量，
     * 所以 TP 必须在**降权之后、放进就绪集可见之前**这一段里写好：
     * 帧里的 $tp 槽（偏移 8）是 ertn 时 ld.d 还原的那一格。 */
    if(tp != 0u)
    {
        arkrtos_port_task_set_tp(arkrtos_task_table[id - 1].stack_ptr,
                                 (unsigned long)tp);
    }
#else
    /* 关档时这个参数不参与任何判据：签名保持不变是为了让两档共用一条
     * 调用路径，不出现「开档多一个分支」。 */
    (void)tp;
#endif

    /* 代码窗口 = 数据窗口 = 这一块可执行 RAM，**两个档位都要写回 TCB**：
     *   - 无分页档（RV32 的 PMP）：U 模式任务能碰的只有 TCB 记的这几个
     *     窗口，漏写就是拿着内核默认窗口（= 自己那 32 KB 栈）起跑；
     *   - 分页档（LA64 等）：arkrtos_copy_from_user / _to_user 用的就是
     *     这一对窗口，漏写时每个用户地址都被判越界 —— 程序照跑，但所有
     *     write() 都回 -EFAULT。这条不是纸面推理：2026-11-19 在 QEMU
     *     LoongArch64 上抓到的读数是 rom=0x0 / ram=0x021f4000(32 KB 栈)，
     *     于是 linux_hello 的控制台输出整段丢失、退出码也不对。 */
    {
        arkrtos_task_t *p_task = &arkrtos_task_table[id - 1];

        p_task->rom_start = (unsigned long)ARKRTOS_ELF_WINDOW_BASE;
        p_task->rom_size  = (uint32)ARKRTOS_ELF_WINDOW_SIZE;
        p_task->ram_start = (unsigned long)ARKRTOS_ELF_WINDOW_BASE;
        p_task->ram_size  = (uint32)ARKRTOS_ELF_WINDOW_SIZE;
#if (ARKRTOS_USE_MPU == 1)
        arkrtos_mpu_build_task(p_task);
#endif
    }

#if (ARKRTOS_USE_PAGING == 1)
    /* 任务必须绑到「段被写进去的那个空间」：否则写的是 frame A、跑的是
     * frame B —— 程序一取指就落进别人的帧。绑定只记一个号，真正切换
     * 发生在下一次调度到它的时候。 */
    (void)arkrtos_paging_bind_task(&arkrtos_task_table[id - 1], space);
#else
    (void)space;    /* 无分页档只有一个空间，不绑定 */
#endif

    /* 台账必须**在离开临界区之前**落账：任务一进就绪集就可能被 tick 切进
     * 去，跑完自退，退出路径（arkrtos_elf_note_task_exit）靠 s_elf_task[]
     * 认人。台账晚一步写，那一次退出码就永远丢了 —— 实测签名是
     * 「[sig] finished after 0 ms, exit code (not reported)」，而且是否命
     * 中取决于调度时序，同一份固件时对时错。这里一次写齐，临界区外再也
     * 没有「任务已可跑、台账还没记」的窗口。 */
    p_info->task = id;
#if (ARKRTOS_USE_EXIT_CODE == 1)
    /* 每一次成功装载是一个新实例：空间与任务号都会被复用，只有序号不回头。 */
    p_info->seq = elf_result_new_instance(space);
#endif
    s_elf_task[space] = id;
#if (ARKRTOS_USE_LINUX_FORK == 1)
    s_elf_gen[space] = arkrtos_task_table[id - 1].generation;
#endif
    s_elf_info[space] = *p_info;
    s_elf_last        = (int32)space;

    /* 原子段落在这里收口：此后任务已降权、窗口已写回、帧已绑定、台账已落，
     * 无论调度器在下一条指令切进来，看到的都是一个完整可跑的上下文。 */
    ARKRTOS_SMP_KERNEL_UNLOCK();
    ARKRTOS_EXIT_CRITICAL(crit);

    return id;
}

/* 参数关：路径非空 -> 签名门 -> argc 范围 -> argv 缺省 -> 逐项非空。
 * 签名故意排在「路径非空」之后、「读 ELF 头」之前：既不让格式错误盖掉
 * 「文件没签名」，也不对空路径白算一遍 HMAC。 */
static int32 elf_prepare_args(const char *path, int32 *p_argc,
                              const char *const **p_argv,
                              const char *argv_auto[1])
{
    int32 argc = *p_argc;
    const char *const *argv = *p_argv;
    uint32 i;

    if((path == 0) || (path[0] == '\0'))
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }

#if (ARKRTOS_USE_EXEC_SIGN == 1)
    /* 签名先于一切：格式都还没看就先确认这份文件是我们签过的。
     * 顺序有讲究——放在参数检查之后、读 ELF 头之前，避免"格式错误"的
     * 报错把"文件没签名"这件事盖掉。 */
    {
        int32 rc = elf_verify_signature(path);

        if(rc != ARKRTOS_ELF_OK)
        {
            return rc;
        }
    }
#endif
    if(argc < 0)
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    if(argc > (int32)ARKRTOS_ELF_MAX_ARGS)
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    /* argv[0] 缺省 = 程序路径：Linux 的 shell 也这么补，
     * 而程序自己按 argv[0] 判断「我是谁」是常见写法，不能给 0。 */
    if((argc == 0) || (argv == 0))
    {
        argv_auto[0] = path;
        argv = argv_auto;
        argc = 1;
    }
    for(i = 0u; i < (uint32)argc; i++)
    {
        if(argv[i] == 0)
        {
            return ARKRTOS_ELF_ERR_PARAM;
        }
    }

    *p_argc = argc;
    *p_argv = argv;
    return ARKRTOS_ELF_OK;
}

/* 窗口切分：顶部往下依次是 argv 区（16 字节对齐）与用户栈；中部是内核借用的
 * upcall 区（SEC-G08：桩页 + 桩栈，4 KB 对齐）；剩下的是可执行区。四段一个都
 * 不能为空——窗口小到放不下属于板级配置错误，不是程序问题。
 *
 * upcall 区放在可执行区与用户栈之间，是为了让「段不得越过可执行区顶」这条
 * 判据同时把桩页保护起来：可执行区顶从 stack_bottom 收窄成 upcall_base，
 * 越界段/入口的判据一字不改，语义自动跟上。 */
static int32 elf_window_layout(unsigned long win_base, unsigned long *p_win_top,
                               unsigned long *p_argv_start,
                               unsigned long *p_stack_bottom,
                               unsigned long *p_upcall_base)
{
    /* T127：切分算式只在共享头里写一份（布局宏），这里不再手写一份。 */
    unsigned long win_top = ARKRTOS_ELF_WIN_TOP;
    unsigned long argv_start = ARKRTOS_ELF_ARGV_START;
    unsigned long stack_bottom = ARKRTOS_ELF_STACK_BOTTOM;
    unsigned long upcall_base = ARKRTOS_ELF_EXEC_TOP;   /* UPCALL=0 时 = stack_bottom */

    if((stack_bottom <= win_base) ||
       (argv_start <= stack_bottom) ||
       (win_top <= argv_start) ||
       (upcall_base <= win_base))
    {
        /* 窗口小到连栈+参数区（或 upcall 区）都放不下：板级配置错误。 */
        return ARKRTOS_ELF_ERR_LAYOUT;
    }

    *p_win_top      = win_top;
    *p_argv_start   = argv_start;
    *p_stack_bottom = stack_bottom;
    *p_upcall_base  = upcall_base;
    return ARKRTOS_ELF_OK;
}

/* upcall 区的三个读数（置 0 档一律回答 0：没有这块区要能从读数上看出来，
 * 而不是给一个看起来正常的地址）。桩页就是区的起点，栈从区顶往下长，
 * 栈顶留 16 字节给桩的入口约定用。 */
static unsigned long elf_upcall_stub_va(unsigned long upcall_base)
{
#if (ARKRTOS_ELF_UPCALL_SIZE == 0u)
    (void)upcall_base;
    return 0ul;
#else
    return upcall_base;
#endif
}

static unsigned long elf_upcall_sp(unsigned long upcall_base)
{
#if (ARKRTOS_ELF_UPCALL_SIZE == 0u)
    (void)upcall_base;
    return 0ul;
#else
    return upcall_base + (unsigned long)(uint32)ARKRTOS_ELF_UPCALL_SIZE - 16ul;
#endif
}

/* 装载时把 upcall 区清零：这块区不归任何 PT_LOAD 管，上一次装载（甚至别的
 * 程序）在这里留下的字节会被下一次的桩当成自己的栈内容。清零不是卫生问题，
 * 是「栈上不许出现别人的数据」的一部分。 */
static void elf_clear_upcall(uint32 space, unsigned long upcall_base,
                             unsigned long stack_bottom)
{
    uint32 len = (uint32)(stack_bottom - upcall_base);

    if(len == 0u)
    {
        return;
    }
#if (ARKRTOS_USE_PAGING == 1)
    elf_zero_window(space, upcall_base, len);
#else
    (void)space;
    elf_memzero((uint8 *)(unsigned long)upcall_base, len);
#endif
}

/* 入口回跳区：必须在可执行区里、且 4 字节对齐。 */
static int32 elf_check_entry(elf_word_t entry, unsigned long win_base,
                             unsigned long stack_bottom)
{
    /* 入口必须落在窗口内且 4 字节对齐：RV32 与 LoongArch 的指令都是 4 字节
     * （RV32 的压缩扩展只让指令可能变短，不会让入口变半字对齐）。 */
    if((entry < (elf_word_t)win_base) ||
       (entry > ((elf_word_t)stack_bottom - 4u)) ||
       ((entry & 3u) != 0u))
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    return ARKRTOS_ELF_OK;
}

/* 段关：先只校验（一个字节都不写），通过了才真写。两遍读同一张段表，
 * 校验不过就绝不在窗口里留下半份镜像。 */

/* 栈关：用户栈与 argv 也在窗口里，铺之前先把地址空间装对。 */
static int32 elf_stack_build(uint32 space, unsigned long win_top,
                             unsigned long argv_start,
                             int32 argc, const char *const argv[],
                             int32 envn, const char *const envp[],
                             elf_aux_t *aux, uint32 auxn,
                             unsigned long *p_sp, unsigned long *p_execfn)
{
    unsigned long sp = 0u;
    int32 rc;
#if (ARKRTOS_USE_PAGING == 1)
    uint32 crit_;
#endif

#if (ARKRTOS_USE_PAGING == 1)
    /* 用户栈与 argv 也在窗口里，铺之前同样把空间装对；装空间与落笔必须
     * 是一个不可分的动作（同 elf_copy_to_window 的根因注释）。 */
    crit_ = ARKRTOS_ENTER_CRITICAL();
    rc = arkrtos_paging_space_activate(space);
    if(rc != 0)
    {
        ARKRTOS_EXIT_CRITICAL(crit_);
        return ARKRTOS_ELF_ERR_WINDOW;
    }
    rc = elf_build_stack(win_top, argv_start, argc, argv, envn, envp,
                         aux, auxn, &sp, p_execfn);
    ARKRTOS_EXIT_CRITICAL(crit_);
#else
    (void)space;
    rc = elf_build_stack(win_top, argv_start, argc, argv, envn, envp,
                         aux, auxn, &sp, p_execfn);
#endif
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }

    *p_sp = sp;
    return ARKRTOS_ELF_OK;
}

/* elf_load 的三个分支块（动态档 / 静态档 / 收尾）共用这块交接状态。抽出来的
* 原因：两个装载分支原先各写一遍「量 → 查范围 → 写镜像 → 记 tp/segs/bytes」，
* elf_load 一路长到 338 行，读的时候很难确认两档用的是不是同一套判据；抽出之后
* elf_load 只剩「准备参数 → 选分支 → 收尾」，两档的差别在各自 helper 里逐行
* 可读，共用的收尾只有一份。*/
typedef struct
{
    const char *path;
    uint32 space;
    elf_word_t phoff;
    uint16 phnum;
    uint16 phentsize;
    elf_word_t entry;
    uint16 etype;
    unsigned long win_base;
    unsigned long stack_bottom;
    unsigned long exec_top;     /* 可执行区顶：upcall 区起点（无 upcall 时 = 栈底） */
    unsigned long upcall_base;  /* upcall 区起点（内核借用，见 elf_window_layout） */
    elf_image_t img;
    uint32 bytes;
    uint32 segs;
    unsigned long tp;
    unsigned long task_entry;
    elf_aux_t *aux;
    uint32 auxn;
    arkrtos_elf_info_t *p_info;
    unsigned long win_top;
    unsigned long argv_start;
    int32 argc;
    const char *const *argv;
    int32 envn;
    const char *const *envp;
    uint32 start_task;
    unsigned long *p_tp;
    uint32 reset_space;         /* 1 = 落笔前把可执行区驻留页清零（execve 原地换镜像） */
} elf_load_state_t;

/* 校验已做完、第一次写窗口之前调：execve 原地换镜像时先清掉旧空间的驻留页，
 * 否则旧程序的堆/mmap 数据会留在新程序的「零页」里（见 elf_reset_space）。
 * 其它装载路径（reset_space == 0）什么都不做。 */
static void elf_prepare_write(elf_load_state_t *st)
{
#if (ARKRTOS_USE_PAGING == 1)
    if(st->reset_space != 0u)
    {
        elf_reset_space(st->space, st->win_base, st->stack_bottom);
    }
#else
    (void)st;
#endif
}

#if (ARKRTOS_USE_DYNLOAD == 1)
/**
* @brief 把 PT_INTERP 的绝对路径映射成本文件命名空间里的真实路径
* @param in  PT_INTERP 原样路径（真发行版是 /lib64/ld.so.1）
* @param out 输出缓冲
* @param cap 缓冲字节数（含结尾 NUL）
* @return ARKRTOS_ELF_OK / ARKRTOS_ELF_ERR_INTERP（拼出来放不下）
* @details `ARKRTOS_ELF_INTERP_ROOT` 为空串时**逐字节原样拷贝**——这是默认档，
*          行为与引入这一项之前完全一致；非空时把它当 chroot 的根，只作用于
*          「读解释器这个文件」，不改进程看到的路径，也不改 ld.so 自己的搜索
*          路径（那是 LD_LIBRARY_PATH / DT_RUNPATH 的事）。重复的斜杠在这里
*          归一，不做任何其它规范化（不改写 `..`，不解析符号链接）。
*/
static int32 elf_interp_path(const char *in, char *out, uint32 cap)
{
    const char *root = ARKRTOS_ELF_INTERP_ROOT;
    uint32 rl = elf_strlen(root);
    uint32 il = elf_strlen(in);
    uint32 skip = 0u;
    uint32 sep = 0u;
    uint32 need;

    if(rl == 0u)
    {
        if((il + 1u) > cap)
        {
            return ARKRTOS_ELF_ERR_INTERP;
        }
        elf_memcpy((uint8 *)out, (const uint8 *)in, il + 1u);
        return ARKRTOS_ELF_OK;
    }
    if((root[rl - 1u] == '/') && (il > 0u) && (in[0] == '/'))
    {
        skip = 1u;
    }
    else if((root[rl - 1u] != '/') && ((il == 0u) || (in[0] != '/')))
    {
        sep = 1u;
    }
    need = rl + il + 1u - skip + sep;
    if(need > cap)
    {
        return ARKRTOS_ELF_ERR_INTERP;
    }
    elf_memcpy((uint8 *)out, (const uint8 *)root, rl);
    if(sep != 0u)
    {
        out[rl] = '/';
    }
    elf_memcpy((uint8 *)(out + rl + sep), (const uint8 *)(in + skip), il + 1u);
    return ARKRTOS_ELF_OK;
}

/**
* @brief 把解释器（ld.so）装进板级给定的区间，并做完全部越界检查
* @param st          交接块；只读 space，累加 bytes
* @param interp_path PT_INTERP 解析出的解释器路径
* @param interp_lo   板级给定的解释器区间下界（ET_DYN 的装载基址）
* @param interp_hi   板级给定的解释器区间上界
* @param p_interp    成功时写回解释器的镜像账（lo/hi/entry/phdr）
* @return ARKRTOS_ELF_OK 或错误码；失败一律折成 ERR_INTERP，
*         因为对调用方而言「主程序没问题、解释器装不上」就是同一个结果
* @details ET_DYN 解释器装到 interp_lo；ET_EXEC 解释器必须本来就链在那里
*          （它的 vaddr 是绝对的，装到别处等于让它跳进空地址）。
*          与主程序分开写成一份：两边共用的只有 elf_measure_image /
*          elf_check_range，而拒绝码不同（主程序给 ERR_LAYOUT，解释器给
*          ERR_INTERP），混在一起最容易把两种失败报成一种。
*/
static int32 elf_load_interp(elf_load_state_t *st, const char *interp_path,
                             unsigned long interp_lo, unsigned long interp_hi,
                             elf_image_t *p_interp)
{
    uint8 ihdr[ELF_EHDR_SIZE];
    elf_word_t ientry = 0;
    elf_word_t iphoff = 0;
    uint16 iphnum = 0u;
    uint16 iphentsize = 0u;
    uint16 itype = 0u;
    unsigned long ibias;
    int32 rc;

    /* ET_DYN 装到板级基址；ET_EXEC 必须本来就链在那里
     * （它的 vaddr 是绝对的，装到别处等于让它跳进空地址）。 */
    rc = elf_read_exact(interp_path, ihdr, ELF_EHDR_SIZE, 0u);
    if(rc != ARKRTOS_ELF_OK)
    {
        return ARKRTOS_ELF_ERR_INTERP;
    }
    rc = elf_check_header(ihdr, &ientry, &iphoff, &iphnum, &iphentsize,
                          &itype);
    if(rc != ARKRTOS_ELF_OK)
    {
        return ARKRTOS_ELF_ERR_INTERP;
    }
    ibias = (itype == (uint16)ELF_TYPE_DYN) ? interp_lo : 0u;

    rc = elf_measure_image(interp_path, iphoff, iphnum, iphentsize,
                           ientry, ibias, p_interp);
    if(rc != ARKRTOS_ELF_OK)
    {
        return ARKRTOS_ELF_ERR_INTERP;
    }
    if((itype == (uint16)ELF_TYPE_EXEC) && (p_interp->lo != interp_lo))
    {
        /* ET_EXEC 解释器没链在板级给的地址上：装载会落在别处，
         * 入口却还是它自己的绝对地址 —— 这种「看起来装上了」的状态
         * 比拒绝更难查。 */
        return ARKRTOS_ELF_ERR_INTERP;
    }
    rc = elf_check_entry((elf_word_t)p_interp->entry, interp_lo, interp_hi);
    if(rc != ARKRTOS_ELF_OK)
    {
        return ARKRTOS_ELF_ERR_INTERP;
    }
    rc = elf_check_range(p_interp, interp_lo, interp_hi);
    if(rc != ARKRTOS_ELF_OK)
    {
        return ARKRTOS_ELF_ERR_INTERP;
    }
    {
        uint32 ibytes = 0u;
        uint32 itls_placed = 0u;
        rc = elf_write_image(interp_path, st->space, iphoff, iphnum,
                             iphentsize, ibias, &ibytes, &itls_placed);
        if(rc != ARKRTOS_ELF_OK)
        {
            return ARKRTOS_ELF_ERR_INTERP;
        }
        st->bytes += ibytes;
    }
    if((st->img.hi > p_interp->lo) && (p_interp->hi > st->img.lo))
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    return ARKRTOS_ELF_OK;
}

/**
* @brief 动态档分支：装主程序、装解释器、铺 Linux 那套 auxv
* @param st          交接块；img / bytes / segs / tp / task_entry / auxn 在这里落地
* @param interp_path PT_INTERP 解析出的解释器路径
* @return ARKRTOS_ELF_OK 或错误码；写镜像之前的所有拒绝都发生在动窗口之前
*/
static int32 elf_load_dynamic(elf_load_state_t *st, const char *interp_path)
{
    unsigned long bias = 0u;
    uint32 tls_placed = 0u;
    int32 rc;

    /* T127：解释器分区不再写死「基址起 1 MiB」。先量主程序，解释器起点取
     * 「实测主程序末尾 8 KB 对齐」与板级 INTERP_BASE 的较大者（板级值只剩
     * 「最低落点」的语义），上界是可执行区顶（扣掉 upcall/栈/argv 之后）。
     * 小主程序（末尾 <= INTERP_BASE）时起点仍等于 INTERP_BASE，与旧几何
     * 逐字节一致；大主程序（如 sqlite3 2.34 MB）把解释器自然顶到它后面。 */
    unsigned long interp_lo;
    unsigned long interp_hi = st->exec_top;
    elf_image_t interp;
    char ipath[ARKRTOS_ELF_INTERP_PATH_MAX + 128u];

    /* ET_DYN 的主程序按窗口基址装载；它的最低 vaddr 必须是 0，
     * 否则"基址"与"vaddr"两个说法就对不上了（明确拒绝，不猜）。 */
    if(st->etype == (uint16)ELF_TYPE_DYN)
    {
        bias = st->win_base;
    }

    /* 先量：ET_DYN 的 e_entry 是相对偏移，必须加过 bias 才能判入口。 */
    rc = elf_measure_image(st->path, st->phoff, st->phnum, st->phentsize,
                           st->entry, bias, &st->img);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
    if((st->etype == (uint16)ELF_TYPE_DYN) && (st->img.lo != st->win_base))
    {
        /* ET_DYN 但最低段不在 0：装载基址就不是 st->win_base 了。 */
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    rc = elf_check_entry((elf_word_t)st->img.entry, st->win_base, st->exec_top);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
    interp_lo = ((st->img.hi + 0x1FFFul) & ~0x1FFFul);
    if(interp_lo < (unsigned long)ARKRTOS_ELF_INTERP_BASE)
    {
        interp_lo = (unsigned long)ARKRTOS_ELF_INTERP_BASE;
    }
    if(interp_lo >= st->exec_top)
    {
        /* 主程序已经顶到（或越过）可执行区顶：解释器没有落脚处。 */
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    /* 主程序不许越进解释器区：越过去就是把两个镜像叠在一起。 */
    rc = elf_check_range(&st->img, st->win_base, st->exec_top);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
    elf_prepare_write(st);
    rc = elf_write_image(st->path, st->space, st->phoff, st->phnum, st->phentsize, bias,
                         &st->bytes, &tls_placed);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
#if (ARKRTOS_USE_ELF_TLS == 1)
    /* 同静态档：只有真铺过块，st->img.tls_va 才是这个任务的 TLS 块地址。 */
    st->tp = (tls_placed != 0u) ? st->img.tls_va : 0u;
#endif
    st->segs = st->img.segs;

    /* PT_INTERP 是绝对路径；本文件命名空间里没有 /lib64 时由 INTERP_ROOT 映射。
     * 映射失败（拼出来超出缓冲）在动窗口之前就拒绝。 */
    rc = elf_interp_path(interp_path, ipath, (uint32)sizeof(ipath));
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
    rc = elf_load_interp(st, ipath, interp_lo, interp_hi, &interp);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
    {
        unsigned long image_end = (st->img.hi > interp.hi) ? st->img.hi : interp.hi;

        s_elf_image_end = (image_end + 0x1FFFul) & ~0x1FFFul;
    }

    /* auxv：Linux 传给 ld.so 的那一套。AT_PHDR 必须真的存在。 */
    if(st->img.phdr == 0u)
    {
        return ARKRTOS_ELF_ERR_LAYOUT;
    }
    elf_aux_add(st->aux, &st->auxn, ELF_AT_PHDR, st->img.phdr);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_PHENT, (uint32)st->phentsize);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_PHNUM, (uint32)st->phnum);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_PAGESZ, 4096u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_BASE, interp.lo);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_ENTRY, st->img.entry);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_UID, 0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_EUID, 0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_FLAGS, 0u);
    /* 与静态档同一套（ld.so 也要 AT_RANDOM 做栈保护种子）。 */
    elf_aux_add(st->aux, &st->auxn, ELF_AT_RANDOM, 0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_EXECFN, 0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_SECURE, 0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_GID,    0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_EGID,   0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_HWCAP,  0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_CLKTCK, 100u);

    st->task_entry = interp.entry;
    st->p_info->dynamic     = 1u;
    st->p_info->interp_base = interp.lo;
    st->p_info->interp_entry = interp.entry;
    return ARKRTOS_ELF_OK;
}
#endif /* ARKRTOS_USE_DYNLOAD == 1 */

/**
* @brief 静态档分支：主程序按 e_vaddr 落位，入口就是 e_entry
* @param st 交接块；字段含义同 elf_load_dynamic
* @details 行为与引入 DYNLOAD 之前逐位一致：判入口、量镜像、查范围、写段、
*          记 tp/segs，再铺一份含 AT_RANDOM / AT_CLKTCK 的 auxv。
*/
static int32 elf_load_static(elf_load_state_t *st)
{
    uint32 tls_placed = 0u;
    int32 rc;

    /* 静态档：行为与 DYNLOAD 之前逐位一致。 */
    rc = elf_check_entry(st->entry, st->win_base, st->exec_top);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }

    rc = elf_measure_image(st->path, st->phoff, st->phnum, st->phentsize,
                           st->entry, 0u, &st->img);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
    rc = elf_check_range(&st->img, st->win_base, st->exec_top);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
    elf_prepare_write(st);
    rc = elf_write_image(st->path, st->space, st->phoff, st->phnum,
                         st->phentsize, 0u, &st->bytes,
                         &tls_placed);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
    /* T127：静态档镜像末尾 = 主程序 PT_LOAD 末尾（8 KB 对齐）。 */
    s_elf_image_end = (st->img.hi + 0x1FFFul) & ~0x1FFFul;
#if (ARKRTOS_USE_ELF_TLS == 1)
    /* 只有装载器真的往窗口里铺过 TLS 字节，那个地址才是「这个任务的
     * TLS 块」。全程被镜像覆盖时它是别人的数据（真实 glibc 的 .tbss
     * 就与 .init_array 同址），此时预置 TP 只会让程序读到别人的字节；
     * 这种程序的 TLS 由它自己的 C 运行时建（glibc: __libc_setup_tls）。 */
    st->tp = (tls_placed != 0u) ? st->img.tls_va : 0u;
#endif
    st->segs = st->img.segs;
    st->task_entry = st->img.entry;

    elf_aux_add(st->aux, &st->auxn, ELF_AT_PAGESZ, 4096u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_ENTRY, st->img.entry);
    if(st->img.phdr != 0u)
    {
        elf_aux_add(st->aux, &st->auxn, ELF_AT_PHDR, st->img.phdr);
        elf_aux_add(st->aux, &st->auxn, ELF_AT_PHENT, (uint32)st->phentsize);
        elf_aux_add(st->aux, &st->auxn, ELF_AT_PHNUM, (uint32)st->phnum);
    }
    /* 静态档也要给 glibc 那一套：AT_RANDOM 是它会立刻解引用的，
     * 缺了就是空指针；AT_SECURE=0 才不会走 setuid 分支；uid/gid
     * 全 0 与「root 起的程序」一致；AT_CLKTCK=100 是 Linux 惯例。
     * AT_RANDOM / AT_EXECFN 的值由 elf_build_stack 回填。 */
    elf_aux_add(st->aux, &st->auxn, ELF_AT_RANDOM, 0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_EXECFN, 0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_SECURE, 0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_UID,    0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_EUID,   0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_GID,    0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_EGID,   0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_HWCAP,  0u);
    elf_aux_add(st->aux, &st->auxn, ELF_AT_CLKTCK, 100u);
    st->p_info->dynamic     = 0u;
    st->p_info->interp_base = 0u;
    st->p_info->interp_entry = 0u;
    return ARKRTOS_ELF_OK;
}

/**
* @brief 收尾：铺用户栈与 argv/auxv，填装载信息，按需起任务
* @param st 交接块；两个装载分支已经写好 img / bytes / segs / tp / task_entry / auxn
* @return ARKRTOS_ELF_OK 或错误码
* @details execve 档（start_task == 0）一个任务都不起，只把入口 / 栈指针 / TLS
*          交回调用方；起任务档里「清兼容层状态 → 注册 → 降权 → MPU 写回」
*          必须是原子段（理由见函数内注释）。
*/
static int32 elf_load_finish(elf_load_state_t *st)
{
    unsigned long sp = 0u;
    unsigned long execfn = 0u;
    uint32 stack_bytes;
    int32 rc;
    int32 id;

    rc = elf_stack_build(st->space, st->win_top, st->argv_start, st->argc,
                         st->argv, st->envn, st->envp,
                         st->aux, st->auxn, &sp, &execfn);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }

    stack_bytes = st->argv_start - st->stack_bottom;

    /* 关键一步：stack_size 取到 argv 区起点，初始 sp 就会落在 argc 上。
     * 这里若改成「传栈大小 32 KB 再多给 16 KB」，sp 会指向参数数组中段，
     * 程序读到的 argc 是某个字符串的字节——一个只在运行期才暴露的错答案。 */
    st->p_info->entry      = st->task_entry;
    st->p_info->bytes      = st->bytes;
    st->p_info->segs       = st->segs;
    st->p_info->argc       = (uint32)st->argc;
    st->p_info->sp         = sp;
    st->p_info->stack_size = stack_bytes;
    st->p_info->upcall_base = st->upcall_base;
    st->p_info->stub_va     = elf_upcall_stub_va(st->upcall_base);
    st->p_info->upcall_sp   = elf_upcall_sp(st->upcall_base);
    st->p_info->task       = 0;
    if(st->p_tp != 0)
    {
        *st->p_tp = st->tp;
    }

    /* execve：镜像已经铺进调用者自己的空间，这里一个任务都不起。
     * 入口/栈/TLS 三个值交给上层写回**当前任务的 trap 帧**。 */
    if(st->start_task == 0u)
    {
        return ARKRTOS_ELF_OK;
    }

    /* 装配期竞态（本轮实测根因之一）：arkrtos_task_register() 内部会把任务
     * 直接挂进就绪集，而「降权」与「MPU 窗口写回」是它之后才发生的两步。
     * 若在这中间被 tick 切走，任务会以半配置状态被切进：跑在 M 模式看到的是
     * 特权，降权后窗口未写回看到的就是 mcause=1 mtval=0x02000000 的取指 fault
     * （5 连跑 2 败的间歇签名）。因此把 注册 → 降权 → MPU 写回 整段做成原子段。 */
#if (ARKRTOS_USE_LINUX_ABI == 1)
    /* 兼容层状态（fd 表、堆游标、信号表）是**内核全局**的，只能属于「正在跑
     * 的那一个程序」。它必须在**新任务被挂进就绪集之前**清空：任务一旦进就绪
     * 集就可能立刻被切进去，第一次 brk/mmap 就会读到上一个程序留下的游标。
     * 实测证据：把清空留在 arkrtos_elf_exec_space 的尾部时，fixture 的 stage1
     * brk(0) 比窗口堆基点高 8192（正是上一个程序 brk+mmap 推掉的量），
     * 「堆游标归零」这条判据随代码布局时红时绿；挪到这里后稳定为基点。 */
    arkrtos_linux_abi_reset();
#endif

    id = elf_start_task(st->task_entry, st->stack_bottom, stack_bytes,
                        st->space, st->tp, sp, st->p_info);
    if(id <= 0)
    {
        return id;
    }

    return ARKRTOS_ELF_OK;
}

/**
* @brief 把一份 ELF64 装进指定地址空间并起一个降权任务
* @param space   目标地址空间（0 .. 空间数-1）；窗口 VA 在每个空间里相同
* @param p_info  成功时填装载读数（不接收失败值）
* @details 空间选择、台账登记、以及"装载完把内核任务原来的视图装回去"
*          都在 arkrtos_elf_exec_space() 里；这里只做"把这份文件装进这一块帧"。
*/
/**
* @brief 把一份 ELF 装进指定地址空间（可选择顺手起一个降权任务）
* @param space      目标地址空间（0 .. 空间数-1）；窗口 VA 在每个空间里相同
* @param p_info     成功时填装载读数（不接收失败值）
* @param start_task 1 = 起一个降权任务（exec / exec_space 这条老路）；
*                   0 = 一个任务都不起，只把入口/栈指针/TLS 交回给调用方
*                   （execve 要把**当前任务自己**的镜像换掉，见
*                   arkrtos_elf_exec_replace）
* @param p_tp       可为 0；非 0 时写回新镜像的 TLS 块地址（0 = 没有预置）
* @param reset_space 1 = 校验通过、第一次写窗口前把可执行区的驻留页清零
*                   （execve 原地换镜像，见 elf_reset_space）；0 = 不动
* @details 静态档与动态档的区别只在「要不要先装一个解释器、入口跳谁」：
*          - 静态档：段按 e_vaddr 落位，入口就是 e_entry；
*          - 动态档（PT_INTERP 存在，ARKRTOS_USE_DYNLOAD=1）：主程序照样落位，
*            解释器装在板级给定的区间里，入口改成解释器的入口，并把
*            AT_PHDR / AT_BASE / AT_ENTRY 等 auxv 铺在用户栈上——这正是
*            Linux 传给 ld.so 的那一套。解释器自己负责加载共享库。
*          没有解释器文件或解释器路径不合法时返回 ERR_INTERP，不半跑。
*/
static int32 elf_load(uint32 space, const char *path, int32 argc,
                      char *argv[], int32 envn, char *envp[],
                      arkrtos_elf_info_t *p_info,
                      uint32 start_task, unsigned long *p_tp,
                      uint32 reset_space)
{
    uint8 hdr[ELF_EHDR_SIZE];
    elf_word_t entry = 0;
    elf_word_t phoff = 0;
    uint16 phnum = 0u;
    uint16 phentsize = 0u;
    uint16 etype = 0u;
    unsigned long win_base = (unsigned long)ARKRTOS_ELF_WINDOW_BASE;
    unsigned long win_top;
    unsigned long argv_start;
    unsigned long stack_bottom;
    unsigned long upcall_base;
    elf_aux_t aux[ARKRTOS_ELF_AUX_MAX];
    elf_load_state_t st;
    int32 rc;
    int32 i;
    const char *const *pargv = (const char *const *)argv;
    const char *const *penvp = (const char *const *)envp;
    const char *argv_auto[1];
    char interp_path[ARKRTOS_ELF_INTERP_PATH_MAX];
#if (ARKRTOS_USE_DYNLOAD == 1)
    int32 has_interp = 0;
#endif

    rc = elf_prepare_args(path, &argc, &pargv, argv_auto);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }

    /* 环境变量：数量/是否给了数组/每项非空，三条都在动窗口之前判。
     * 0 个是合法输入，此时 penvp 允许为 0（与没有这一项时逐字节相同）。 */
    if((envn < 0) || (envn > (int32)ARKRTOS_ELF_MAX_ENVS) ||
       ((envn > 0) && (envp == 0)))
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    /* 单项长度也在这里判：elf_build_stack 里那一条是同一条纪律的第二道
     * 闸（防御纵深），但它在**段已经写进窗口之后**才跑到——真要在那里才
     * 拒绝，调用者拿到的就是一个被覆盖掉一半的地址空间。参数错误必须可
     * 返回，所以长度必须和 argc 的上限一样在动窗口之前判完。 */
    for(i = 0; i < envn; i++)
    {
        if((penvp[i] == 0) ||
           (elf_strlen(penvp[i]) >= ARKRTOS_ELF_MAX_ENV_LEN))
        {
            return ARKRTOS_ELF_ERR_PARAM;
        }
    }

    rc = elf_window_layout(win_base, &win_top, &argv_start, &stack_bottom,
                           &upcall_base);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }

    /* upcall 区先清空再装段：它在段之后清就会把越界写入的字节盖掉，
     * 而越界本来就该在 elf_check_range 那里被拒。 */
    elf_clear_upcall(space, upcall_base, stack_bottom);

    rc = elf_read_exact(path, hdr, ELF_EHDR_SIZE, 0u);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }
    rc = elf_check_header(hdr, &entry, &phoff, &phnum, &phentsize, &etype);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }

#if (ARKRTOS_USE_DYNLOAD == 1)
    /* 先判 PT_INTERP：动态档才有后面的"装解释器 + 铺 auxv"。 */
    rc = elf_find_interp(path, phoff, phnum, phentsize, interp_path,
                         (uint32)sizeof(interp_path));
    if(rc < 0)
    {
        return rc;
    }
    has_interp = (rc == 1) ? 1 : 0;
#else
    /* 动态链接没编进内核：明确拒绝，不半跑。 */
    rc = elf_find_interp(path, phoff, phnum, phentsize, interp_path,
                         (uint32)sizeof(interp_path));
    if(rc < 0)
    {
        return rc;
    }
    if(rc == 1)
    {
        return ARKRTOS_ELF_ERR_FORMAT;
    }
#endif

    /* 交接块：两个分支都往这里写结果，收尾（铺栈、起任务）只有一份。 */
    st.path = path;
    st.space = space;
    st.phoff = phoff;
    st.phnum = phnum;
    st.phentsize = phentsize;
    st.entry = entry;
    st.etype = etype;
    st.win_base = win_base;
    st.stack_bottom = stack_bottom;
    st.exec_top = upcall_base;
    st.upcall_base = upcall_base;
    st.bytes = 0u;
    st.segs = 0u;
    st.tp = 0u;
    st.task_entry = 0u;
    st.aux = aux;
    st.auxn = 0u;
    st.p_info = p_info;
    st.win_top = win_top;
    st.argv_start = argv_start;
    st.argc = argc;
    st.argv = pargv;
    st.envn = envn;
    st.envp = penvp;
    st.start_task = start_task;
    st.p_tp = p_tp;
    st.reset_space = reset_space;

#if (ARKRTOS_USE_DYNLOAD == 1)
    if(has_interp != 0)
    {
        rc = elf_load_dynamic(&st, interp_path);
    }
    else
#endif /* ARKRTOS_USE_DYNLOAD */
    {
        rc = elf_load_static(&st);
    }
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }

    return elf_load_finish(&st);
}


/**
* @brief 装一个 ELF 程序，返回它落到哪个地址空间
* @param path     VFS 路径
* @param argc     argv 个数（0 或缺省 argv 时按 Linux 习惯填成 path）
* @param argv     argv 数组
* @param p_space  可为 0；成功时写回这次装载用的空间号
* @return ARKRTOS_ELF_OK / 负错误码（含 ARKRTOS_ELF_ERR_BUSY：空间全占着）
* @details U-2（2026-11-17）：装载不再假设"只有一块窗口"。先挑一个没有
*          活实例的空间，把它装进窗口，把段写进那块帧，任务绑上去，然后把
*          内核任务原来的视图装回去。挑空间只看台账，不看地址：窗口 VA
*          在所有空间里都是同一个值，这个值本身不携带任何身份。
*/
int32 arkrtos_elf_exec_space(const char *path, int32 argc, char *argv[],
                             uint32 *p_space)
{
    /* 没有环境变量：envn=0、envp=0，与 T119 之前的 elf_load 调用逐字节相同。 */
    return arkrtos_elf_exec_space_env(path, argc, argv, 0, 0, p_space);
}

/**
* @brief 同 arkrtos_elf_exec_space，另带 envn/envp（T119）
* @details envn/envp 原样交给 elf_load 铺到新程序栈上（argv 之后、auxv
*          之前，与 Linux 同一布局）。校验（数量、数组非空、单项长度）
*          都在 elf_load 里、动窗口之前做完，这里不另写一套。
*/
int32 arkrtos_elf_exec_space_env(const char *path, int32 argc, char *argv[],
                                 int32 envn, char *envp[], uint32 *p_space)
{
    uint32 space;
    uint32 prev = 0u;
    int32 rc;
    arkrtos_elf_info_t info;

    if(p_space != 0)
    {
        *p_space = 0u;
    }

    /* 先把死亡空间（没有活任务绑定）的帧还回池子，再挑空空间：
     * 否则上一轮 fork 的子进程占着的帧还在，装载新程序会撞上帧池空。 */
#if (ARKRTOS_USE_PAGING == 1)
    elf_release_dead_spaces(elf_space_capacity());
#endif

    /* 空间全占着时返回 BUSY —— 与 U-1 之前"窗口被占"是同一个语义，
     * 只是判据从"有没有一个实例"变成"还有没有空空间"。 */
    for(space = 0u; space < elf_space_capacity(); space++)
    {
        if(elf_slot_busy(space) == 0)
        {
#if (ARKRTOS_USE_PAGING == 1)
            /* 被绑定的活任务（例如 R3 演示）占着的空间不算空：
             * 抢过来会在退出时把它的帧还池，任务下次恢复就落到零页上。 */
            if(arkrtos_paging_space_task_live(space) == 0u)
#endif
            {
                break;
            }
        }
    }
    if(space >= elf_space_capacity())
    {
        return ARKRTOS_ELF_ERR_BUSY;
    }

    info.entry      = 0u;
    info.bytes      = 0u;
    info.segs       = 0u;
    info.argc       = 0u;
    info.sp         = 0u;
    info.stack_size = 0u;
    info.task       = 0;
    info.dynamic    = 0u;
    info.interp_base = 0u;
    info.interp_entry = 0u;
    info.upcall_base = 0ul;
    info.stub_va     = 0ul;
    info.upcall_sp   = 0ul;
#if (ARKRTOS_USE_EXIT_CODE == 1)
    info.exit_code  = 0;
    info.exit_code_set = 0u;
    info.exit_by_signal = 0u;
#endif

#if (ARKRTOS_USE_PAGING == 1)
    /* 空间回收（U-3 遗留）：挑中的空间一定没有活实例（上面按台账挑的），
     * 所以先把上次用过的帧还回池子，让 activate() 重新要一块。两个作用：
     * 装载永远落在没有旧内容的帧上，且反复 exec 不会把帧池一格一格吃干。 */
    (void)arkrtos_paging_space_release(space);

    /* 装载期间窗口必须指着目标空间；失败也要装回去，否则 shell 之后的
     * 每一条内存命令读到的都是别人的帧。 */
    prev = arkrtos_paging_space_current();
    (void)arkrtos_paging_space_activate(space);
#endif

    rc = elf_load(space, path, argc, argv, envn, envp, &info, 1u, 0, 0u);

#if (ARKRTOS_USE_PAGING == 1)
    (void)arkrtos_paging_space_activate(prev);
#else
    (void)prev;
#endif

    if(rc != ARKRTOS_ELF_OK)
    {
        /* 失败的装载不留台账：那块帧里可能是半个程序，但空间仍算空着，
         * 下一次用一个合法镜像覆盖掉它。 */
        return rc;
    }

    /* 台账（s_elf_task / s_elf_info / 实例序号）已经在 elf_start_task 的原子
     * 段里落完了 —— 那里是任务第一次可被调度的位置，晚一步就会丢退出码。 */

    if(p_space != 0)
    {
        *p_space = space;
    }

    /* Linux 兼容层状态的清空在 elf_load 里、新任务入就绪集之前做完了
     * （见那里的注释：放在这里会让新任务先跑一步）。 */

    return ARKRTOS_ELF_OK;
}

#if (ARKRTOS_USE_LINUX_FORK == 1)
/* fork 用的内核静态栈：只为了让 arkrtos_task_register() 有地方写它的初始帧。
 * 真正的栈指针在下面被改成「父任务这次系统调用的 trap 帧 VA」，于是这块
 * 内存只活到本次调用结束，子任务永远不会执行到它上面。4 KB 足够放下本
 * 端口最大的一种帧（LASX 档 2080 字节，T107 起是最大一档）加 16 字节
 * 对齐与栈底保护字。2 KB（512 字）在 LASX 帧下会从缓冲前面越界 32 字节。 */
#define ELF_FORK_SCRATCH_WORDS   (1024u)
static uint32 s_elf_fork_scratch[ELF_FORK_SCRATCH_WORDS];

/**
* @brief fork / vfork 共用实现（U-19 + T132）
* @param p_svc_ctx    当前任务这次系统调用的 trap 帧（同时是子空间里的同一 VA）
* @param child_stack  0 = 子帧落在父帧的同一 VA（fork）；非 0 = 子帧造在
*                     child_stack 顶下（CLONE_VM|CLONE_VFORK，vfork 形态）
* @param p_child_task  可为 0；成功时写回子任务号
* @param p_child_space 可为 0；成功时写回子任务绑定的空间号
* @details 实现顺序刻意是「先复制、后注册」：
*            1) 挑一个没有活实例、且不是父自己的空间；
*            2) 先释放它上一轮的帧（一定没有活实例），再整份复制父空间；
*            3) 把父这次系统调用的 trap 帧写成子空间里的同一 VA（a0 = 0），
*               或按 child_stack 在子栈顶下造帧（SP = child_stack、a0 = 0）；
*            4) 最后才在一个临界区里注册任务、把 TCB 的窗口/栈/入口改成
*               子任务自己的值、绑定空间。
*          顺序不能反：register 会把任务直接挂进就绪集，而「降权 / 窗口
*          写回 / 绑定」是它之后的事 —— 被 tick 切走就会得到一个跑在错帧
*          上的半配置任务（与装载器那条路径同一个坑，见 elf_start_task）。
*          前三步都可回滚（失败就把子空间还回池子）；第四步之后不再失败。
*          child_stack 非 0 时栈字段沿用线程写法（只给栈顶、栈大小记 0、
*          不布防栈底保护字），并在 bind_task 之后再写 stack_ptr（帧 VA）。
*/
static int32 elf_fork_common(void *p_svc_ctx, unsigned long child_stack,
                             int32 *p_child_task, uint32 *p_child_space)
{
    uint32 parent_space;
    uint32 space;
    uint32 crit;
    int32  parent_id = arkrtos_current_task_id;
    arkrtos_task_t *p_parent;
    unsigned long frame_va = 0ul;
    int32  rc;
    int32  id;

    if(p_child_task != 0)
    {
        *p_child_task = 0;
    }
    if(p_child_space != 0)
    {
        *p_child_space = 0u;
    }

    if((p_svc_ctx == 0) || (parent_id <= 0) ||
       (parent_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }

    p_parent = &arkrtos_task_table[parent_id - 1];
    if(p_parent->is_priv != 0u)
    {
        /* 内核任务没有用户窗口，也就没有「复制一份进程」这回事。 */
        return ARKRTOS_ELF_ERR_PARAM;
    }

#if (ARKRTOS_USE_APP_QUOTA == 1)
    /* 在动空间与帧之前就拒绝：超配额不该先复制 2 MB 再把失败还回去。 */
    if(elf_app_task_count(p_parent->app_owner) >= (uint32)ARKRTOS_APP_MAX_TASKS)
    {
        return ARKRTOS_ELF_ERR_QUOTA;
    }
#endif

#if (ARKRTOS_USE_PAGING == 1)
    parent_space = arkrtos_paging_space_of(p_parent);
#else
    return ARKRTOS_ELF_ERR_PARAM;
#endif

#if (ARKRTOS_USE_PAGING == 1)
    /* 同 exec_space_env：先把死亡空间的帧还回池子，新子空间才有帧可复制。 */
    elf_release_dead_spaces(parent_space);
#endif

    for(space = 0u; space < elf_space_capacity(); space++)
    {
        if((space != parent_space) && (elf_slot_live(space) == 0)
#if (ARKRTOS_USE_PAGING == 1)
           && (arkrtos_paging_space_task_live(space) == 0u)
#endif
          )
        {
            break;
        }
    }
    if(space >= elf_space_capacity())
    {
        return ARKRTOS_ELF_ERR_BUSY;
    }

    /* 上一轮的帧先还回去（这个空间没有活实例），让复制落在干净的目标上。
     * 这一步不切窗口：调用者正站在窗口里跑系统调用。 */
    (void)arkrtos_paging_space_release(space);

    rc = arkrtos_paging_space_clone(parent_space, space);
    if(rc != 0)
    {
        return (rc == -2) ? ARKRTOS_ELF_ERR_BUSY : ARKRTOS_ELF_ERR_NOMEM;
    }

    if(child_stack == 0ul)
    {
        rc = arkrtos_port_paging_clone_frame(p_svc_ctx, space);
    }
    else
    {
        rc = arkrtos_port_paging_thread_frame(p_svc_ctx, space, child_stack,
                                              0ul, &frame_va);
    }
    if(rc != 0)
    {
        (void)arkrtos_paging_space_release(space);
        return ARKRTOS_ELF_ERR_NOMEM;
    }

    crit = ARKRTOS_ENTER_CRITICAL();
    id = arkrtos_task_register((void (*)(void))p_parent->entry,
                               s_elf_fork_scratch,
                               (uint32)sizeof(s_elf_fork_scratch),
                               p_parent->priority, 0u);
    if(id <= 0)
    {
        ARKRTOS_EXIT_CRITICAL(crit);
        (void)arkrtos_paging_space_release(space);
        return ARKRTOS_ELF_ERR_NOMEM;
    }

    {
        arkrtos_task_t *p_child = &arkrtos_task_table[id - 1];

        p_child->is_priv      = 0u;
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
        /* fork 的孩子继承父的 CPU 掩码（Linux：fork 复制 sched_affinity）。 */
        elf_inherit_affinity(id, ARKRTOS_TASK_IDX(p_parent));
#endif
        p_child->rom_start    = p_parent->rom_start;
        p_child->rom_size     = p_parent->rom_size;
        p_child->ram_start    = p_parent->ram_start;
        p_child->ram_size     = p_parent->ram_size;
#if (ARKRTOS_USE_APP_QUOTA == 1)
        p_child->app_owner    = p_parent->app_owner;   /* 同一个 App 的额度 */
#endif
        p_child->entry        = p_parent->entry;
        if(child_stack == 0ul)
        {
            p_child->stack_bottom = p_parent->stack_bottom;
            p_child->stack_top    = p_parent->stack_top;
            p_child->stack_size   = p_parent->stack_size;
            /* 子任务恢复的现场就是那一帧：同一个 VA 在子空间里指向子自己的
             * 拷贝（clone_frame 已经把 a0 改成 0）。 */
            p_child->stack_ptr    = (unsigned long)p_svc_ctx;
#if (ARKRTOS_USE_STACK_USAGE == 1)
            p_child->stack_peak_low = p_parent->stack_peak_low;
#endif
#if (ARKRTOS_USE_STACK_GUARD == 1)
            /* 栈底保护字在窗口里，复制空间时一起带过来了；这里只登记「可查」。 */
            p_child->stack_guard_armed    = 1u;
            p_child->stack_guard_reported = 0u;
#endif
        }
        else
        {
            /* vfork 形态：调用方另给了一条栈（与线程同口径 —— 只知道栈顶，
             * 不知道栈底），帧造在那条栈顶下（thread_frame 负责）。 */
            p_child->stack_top    = child_stack;
            p_child->stack_bottom = (uint32 *)0;
            p_child->stack_size   = 0u;
            p_child->stack_ptr    = (unsigned long)p_svc_ctx;
#if (ARKRTOS_USE_STACK_USAGE == 1)
            p_child->stack_peak_low = child_stack;
#endif
#if (ARKRTOS_USE_STACK_GUARD == 1)
            p_child->stack_guard_armed    = 0u;
            p_child->stack_guard_reported = 0u;
#endif
        }
#if (ARKRTOS_USE_EXIT_CODE == 1)
        p_child->exit_code     = 0;
        p_child->exit_code_set = 0u;
#endif
#if (ARKRTOS_USE_MPU == 1)
        arkrtos_mpu_build_task(p_child);
#endif
        (void)arkrtos_paging_bind_task(p_child, space);
        if(child_stack != 0ul)
        {
            /* 与线程同一理由：bind_task 可能按初始帧重造现场，帧 VA 在它
             * 之后才写进 stack_ptr。 */
            p_child->stack_ptr = frame_va;
        }
    }

    /* 台账：子空间如实登记。s_elf_last **不动** —— 「上一次装载读数」问的
     * 是装载，不是这次 fork；动它会让装配方读到子进程的信息。
     *
     * 与 elf_start_task 同一个理由必须写在临界区里：子任务已经进了就绪集，
     * 一出临界区就可能被切进去跑完自退；退出路径靠 s_elf_task[] 认人，台账
     * 晚一步写，子进程的退出码就丢了（签名同 exec：exit code (not reported)）。 */
    s_elf_task[space] = id;
#if (ARKRTOS_USE_LINUX_FORK == 1)
    s_elf_gen[space] = arkrtos_task_table[id - 1].generation;
#endif
    if(s_elf_info[parent_space].task > 0)
    {
        s_elf_info[space] = s_elf_info[parent_space];
    }
    else
    {
        /* 父的装载读数没登记（不该发生，但绝不把垃圾当读数传下去）。 */
        s_elf_info[space].entry      = 0ul;
        s_elf_info[space].bytes      = 0u;
        s_elf_info[space].segs       = 0u;
        s_elf_info[space].argc       = 0u;
        s_elf_info[space].sp         = 0ul;
        s_elf_info[space].stack_size = 0u;
        s_elf_info[space].dynamic    = 0u;
        s_elf_info[space].interp_base  = 0ul;
        s_elf_info[space].interp_entry = 0ul;
        s_elf_info[space].upcall_base  = 0ul;
        s_elf_info[space].stub_va      = 0ul;
        s_elf_info[space].upcall_sp    = 0ul;
    }
    s_elf_info[space].task = id;
#if (ARKRTOS_USE_EXIT_CODE == 1)
    s_elf_info[space].exit_code      = 0;
    s_elf_info[space].exit_code_set  = 0u;
    s_elf_info[space].exit_by_signal = 0u;
#endif

    ARKRTOS_EXIT_CRITICAL(crit);

    if(p_child_task != 0)
    {
        *p_child_task = id;
    }
    if(p_child_space != 0)
    {
        *p_child_space = space;
    }

    return ARKRTOS_ELF_OK;
}

/**
* @brief 复制当前任务（U-19：Linux clone/fork 的内核落地）
* @details 见 elf_fork_common；child_stack == 0，子帧与父帧同一 VA。
* @note 只在 ARKRTOS_USE_LINUX_FORK == 1 时存在。
*/
int32 arkrtos_elf_fork(void *p_svc_ctx, int32 *p_child_task,
                       uint32 *p_child_space)
{
    return elf_fork_common(p_svc_ctx, 0ul, p_child_task, p_child_space);
}

/**
* @brief 复制当前任务并让子任务从指定的用户栈起跑（T132：CLONE_VM|CLONE_VFORK）
* @param p_svc_ctx    当前任务这次系统调用的 trap 帧（模板）
* @param child_stack  子任务的用户栈顶（非 0、16 字节对齐）
* @param p_child_task  可为 0；成功时写回子任务号
* @param p_child_space 可为 0；成功时写回子任务绑定的空间号
* @return 同 arkrtos_elf_fork；child_stack 为 0 或未对齐时 PARAM
* @details 与 arkrtos_elf_fork 走同一条「挑空间 / 复制 / 登记 / 台账」路径，
*          唯一差别是子初始帧造在子空间里 child_stack - 帧长（SP =
*          child_stack、a0 = 0、其余寄存器继承父）。这是 fork 复制语义，
*          不是真正共享地址空间的 vfork（父子各一份空间，边界见 T132 判据）。
* @note 只在 ARKRTOS_USE_LINUX_FORK == 1 时存在。
*/
int32 arkrtos_elf_fork_stack(void *p_svc_ctx, unsigned long child_stack,
                             int32 *p_child_task, uint32 *p_child_space)
{
    if((child_stack == 0ul) || ((child_stack & 15ul) != 0ul))
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    return elf_fork_common(p_svc_ctx, child_stack, p_child_task, p_child_space);
}
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */

#if (ARKRTOS_USE_LINUX_THREAD == 1)
/* 线程注册用的内核静态栈：与 fork 的那份同构，只有一个用途 ——
 * arkrtos_task_register() 要一块能写初始帧的地方。注册完立刻把 TCB 的
 * stack_ptr 改成用户帧，于是这块内存活到本次调用结束。
 * 单份够用：register 与「改 stack_ptr」在同一个临界区里，另一核进不来，
 * 而离开临界区时子任务的 stack_ptr 已经指向它自己的栈了。 */
static uint32 s_elf_thread_scratch[ELF_FORK_SCRATCH_WORDS];

/**
* @brief 在当前任务的同一份地址空间里再起一个任务（U-25：CLONE_THREAD）
* @details 顺序与 fork 同源，但少了「挑空间 / 复制空间 / 写同一 VA 的帧」：
*          1) 帧直接造在 child_stack 顶上下一个帧长处（port 负责要帧、清零、
*             写寄存器）；
*          2) 临界区里注册任务，把 TCB 的窗口/入口/栈改成线程自己的；
*          3) **先 bind_task，再改 stack_ptr**：bind_task 在 SMP 档会检查
*             「stack_ptr + 帧长 == stack_top」，正好成立时会把这一帧当初始
*             帧重造（ERA 改成 entry）。线程的现场是真的现场，不能被重造。
*          失败时那几对新帧留在空间里（它们已经记在空间账上，空间回收时一起
*          还回去）；这里不逐个还帧，因为还帧要把对号从空间账上抹掉，而抹错
*          一格就是别的线程的栈。
*          台账不维护计数器：组长死没死由 elf_slot_live 现场数（见那里的注释）。
*/
int32 arkrtos_elf_thread(void *p_svc_ctx, unsigned long child_stack,
                         unsigned long child_tls, int32 *p_child_task,
                         void (*p_hook)(int32 parent, int32 child))
{
    uint32 parent_space;
    uint32 crit;
    int32  parent_id = arkrtos_current_task_id;
    arkrtos_task_t *p_parent;
    unsigned long frame_va = 0ul;
    int32  rc;
    int32  id;

    if(p_child_task != 0)
    {
        *p_child_task = 0;
    }
    if((p_svc_ctx == 0) || (parent_id <= 0) ||
       (parent_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }

    p_parent = &arkrtos_task_table[parent_id - 1];
    if(p_parent->is_priv != 0u)
    {
        /* 内核任务没有用户窗口，也就没有「同空间再起一个」这回事。 */
        return ARKRTOS_ELF_ERR_PARAM;
    }

#if (ARKRTOS_USE_APP_QUOTA == 1)
    /* 线程也要算额度：一个 App 用线程把任务表塞满，与用进程塞满是一回事。 */
    if(elf_app_task_count(p_parent->app_owner) >= (uint32)ARKRTOS_APP_MAX_TASKS)
    {
        return ARKRTOS_ELF_ERR_QUOTA;
    }
#endif

#if (ARKRTOS_USE_PAGING == 1)
    parent_space = arkrtos_paging_space_of(p_parent);
#else
    return ARKRTOS_ELF_ERR_PARAM;
#endif

    rc = arkrtos_port_paging_thread_frame(p_svc_ctx, parent_space, child_stack,
                                          child_tls, &frame_va);
    if(rc != 0)
    {
        return ARKRTOS_ELF_ERR_NOMEM;
    }

    crit = ARKRTOS_ENTER_CRITICAL();
    id = arkrtos_task_register((void (*)(void))p_parent->entry,
                               s_elf_thread_scratch,
                               (uint32)sizeof(s_elf_thread_scratch),
                               p_parent->priority, 0u);

    if(id <= 0)
    {
        ARKRTOS_EXIT_CRITICAL(crit);
        return ARKRTOS_ELF_ERR_NOMEM;
    }

    {
        arkrtos_task_t *p_child = &arkrtos_task_table[id - 1];

        p_child->is_priv      = 0u;
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
        /* 线程与父共享同一个进程，CPU 掩码当然也继承（Linux：clone 复制）。 */
        elf_inherit_affinity(id, ARKRTOS_TASK_IDX(p_parent));
#endif
        p_child->rom_start    = p_parent->rom_start;
        p_child->rom_size     = p_parent->rom_size;
        p_child->ram_start    = p_parent->ram_start;
        p_child->ram_size     = p_parent->ram_size;
        p_child->entry        = p_parent->entry;
#if (ARKRTOS_USE_APP_QUOTA == 1)
        p_child->app_owner    = p_parent->app_owner;   /* 线程与进程同一个额度 */
#endif
        /* 线程只拿到栈顶，拿不到栈的大小：clone(2) 的契约就是「栈由调用者
         * 自己 mmap，内核只管从哪开始」。所以大小记 0、栈底保护字不布防 ——
         * 假装知道边界比不知道更危险。 */
        p_child->stack_top    = child_stack;
        /* 栈底记 0 = 未知。早先这里写的是 child_stack（也就是栈顶），
         * 于是调度器「psp < stack_bottom 即溢出」一条判据对线程恒为真，
         * 只要线程在 RUNNING 状态下被节拍抢占就被静默摘除（实测 2.5%）。
         * 未知就记未知：0 让 guard/溢出两条判据都跳过。 */
        p_child->stack_bottom = (uint32 *)0;
        p_child->stack_size   = 0u;
#if (ARKRTOS_USE_STACK_USAGE == 1)
        p_child->stack_peak_low = child_stack;
#endif
#if (ARKRTOS_USE_STACK_GUARD == 1)
        p_child->stack_guard_armed    = 0u;
        p_child->stack_guard_reported = 0u;
#endif
#if (ARKRTOS_USE_EXIT_CODE == 1)
        p_child->exit_code     = 0;
        p_child->exit_code_set = 0u;
#endif
#if (ARKRTOS_USE_MPU == 1)
        arkrtos_mpu_build_task(p_child);
#endif
        (void)arkrtos_paging_bind_task(p_child, parent_space);
        /* 绑定之后再改 stack_ptr：见函数头的第 3 条。 */
        p_child->stack_ptr = frame_va;
        /* 记账回调也必须在临界区里：子任务一离开这里就可能被切上 CPU，
         * 等它第一次进 ABI 时再绑槽就已经晚了（见 elf.h 的注释）。 */
        if(p_hook != 0)
        {
            p_hook(parent_id, id);
        }
    }

    ARKRTOS_EXIT_CRITICAL(crit);

    if(p_child_task != 0)
    {
        *p_child_task = id;
    }

    return ARKRTOS_ELF_OK;
}
#endif /* ARKRTOS_USE_LINUX_THREAD == 1 */

/**
* @brief 兼容入口：装一个 ELF 程序，不关心它落到哪个空间
*/
int32 arkrtos_elf_exec(const char *path, int32 argc, char *argv[])
{
    return arkrtos_elf_exec_space(path, argc, argv, 0);
}

/**
* @brief 把当前任务自己的镜像原地换掉（Linux execve 的内核落地）
* @details 三件事决定了它不能走 arkrtos_elf_exec_space()：
*          1) 不起新任务——execve 换的是镜像，不是进程；任务号必须保持不变，
*             否则程序里的 getpid() 前后不同，fd 与定时器也没了归属；
*          2) 写的是**自己现在这块空间**：新镜像覆盖旧镜像的段。窗口 VA 在
*             所有空间里相同，所以这一步不需要换页表；内核自己也跑在别的
*             地址上（低 16 MB），覆盖 App 页不影响正在执行的代码；
*          3) 旧镜像的用户栈只被**帧之外**的部分复用：新镜像的段必须落在
*             stack_bottom 以下（elf_check_range 已经守住），而 trap 帧与
*             内核 C 栈在 stack_bottom..argv_start 之间，一个字节都不重叠。
*          这一步之后旧镜像的代码/数据已经不可用，所以调用者必须在调用**之前**
*          把 argv 字符串拷到内核里（见 arkrtos_linux_abi.c 的 lx_execve）。
*          失败时窗口里可能已经躺着半个新镜像（与 arkrtos_elf_exec_space 同一
*          口径）：旧镜像的段若已被覆盖就回不去了，所以调用者要按 Linux 的
*          语义返回错误——这条路径上「失败」意味着程序状态已不可信。实际
*          顺序是：先只校验（量镜像、判范围）再写，校验不过时窗口一个字节
*          未动，旧镜像继续跑。
*          T129：这块空间可能是 fork 克隆来的（整包留着父进程的驻留页），所以
*          在校验通过、真正落笔之前先把可执行区的驻留页清零（reset_space = 1），
*          新程序的堆/匿名 mmap 才能拿到真正的零页；否则旧程序的数据会留在新
*          程序的零页里（xargs fork 后 exec tree 时 ld.so 断言失败就是这么来的）。
*/
int32 arkrtos_elf_exec_replace(const char *path, int32 argc, char *argv[],
                               int32 envn, char *envp[],
                               arkrtos_elf_info_t *p_info,
                               unsigned long *p_tp)
{
    arkrtos_elf_info_t info;
    uint32 space = 0u;
    unsigned long tp = 0u;
    int32 id;
    int32 rc;

    if((p_info == 0) || (p_tp == 0))
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    id = (int32)arkrtos_current_task_id;
    if(id <= 0)
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
#if (ARKRTOS_USE_PAGING == 1)
    /* 自己绑在哪块空间就装到哪块空间：这里不挑空间、也不换页表。 */
    space = arkrtos_paging_space_of(&arkrtos_task_table[id - 1]);
#endif

    info.entry      = 0u;
    info.bytes      = 0u;
    info.segs       = 0u;
    info.argc       = 0u;
    info.sp         = 0u;
    info.stack_size = 0u;
    info.task       = 0;
    info.dynamic    = 0u;
    info.interp_base = 0u;
    info.interp_entry = 0u;
    info.upcall_base = 0ul;
    info.stub_va     = 0ul;
    info.upcall_sp   = 0ul;
#if (ARKRTOS_USE_EXIT_CODE == 1)
    info.exit_code  = 0;
    info.exit_code_set = 0u;
    info.exit_by_signal = 0u;
#endif

    /* reset_space = 1：这块空间是自己当前在用的（可能是 fork 克隆来的整包
     * 旧驻留页），落笔前必须先把可执行区的驻留页清零，见 elf_reset_space。 */
    rc = elf_load(space, path, argc, argv, envn, envp, &info, 0u, &tp, 1u);
    if(rc != ARKRTOS_ELF_OK)
    {
        return rc;
    }

    /* 台账跟着执行流走：这块空间的活实例还是同一个任务号，只是读数换了。 */
    info.task         = id;
#if (ARKRTOS_USE_EXIT_CODE == 1)
    info.seq          = elf_result_new_instance(space);
#endif
    s_elf_task[space] = id;
#if (ARKRTOS_USE_LINUX_FORK == 1)
    s_elf_gen[space] = arkrtos_task_table[id - 1].generation;
#endif
    s_elf_info[space] = info;
    s_elf_last        = (int32)space;

    *p_info = info;
    *p_tp   = tp;
    return ARKRTOS_ELF_OK;
}

/* 退出码当场落账（见 arkrtos_elf.h 里的说明）。必须是纯记账：不许睡眠、
 * 不许碰用户内存、不许在这里调度——它跑在退出路径上，调用方刚把自己
 * 从就绪集里摘掉。 */
void arkrtos_elf_note_task_exit(int32 task_id, int32 code)
{
    uint32 space;

    if(task_id <= 0)
    {
        return;
    }

    for(space = 0u; space < (uint32)ELF_INST_MAX; space++)
    {
        int32 leader = s_elf_task[space];

        if(leader <= 0)
        {
            continue;
        }

#if (ARKRTOS_USE_LINUX_FORK == 1)
        /* 号与代次都对上才是这一格的组长：任务号会被复用，只比号会把
         * 后来者的退出码记到上一个实例的账上。 */
        if(elf_slot_owns(space, leader) == 0u)
        {
            continue;
        }
        if(leader != task_id)
        {
            continue;
        }
#else
        if(leader != task_id)
        {
            continue;
        }
#endif

#if (ARKRTOS_USE_EXIT_CODE == 1)
        /* 退出码只认组长自己上报的那一次；同组其它线程退出不带码。 */
        if(s_elf_info[space].exit_code_set == 0u)
        {
            /* 「被信号杀死」由 TCB 带进来：调用点（默认动作 / 用户态故障）在
             * 结束任务前置好 exit_by_signal，这里只搬运，不猜。 */
            elf_result_record(space, task_id, code,
                              (uint32)arkrtos_task_table[task_id - 1].exit_by_signal);
        }
#else
        (void)code;
#endif

        /* 这里**不释放空间**。释放的语义是「读数已经交出去、空间可以给下一个
         * 程序了」，只有 elf_slot_live() 在调用方轮询时才知道那一刻到了。
         * 2026-12-02 试过在这里提前释放，实测立刻反噬：pipe 夹具刚 exit(55)，
         * 空间就被判空，mod 演示抢到同一块空间并 exit(3)，pipe 那边的等待循环
         * 醒来后读到的已是模块的 3（[pipe] finished after 20 ms, exit code 3）。
         * 所以这里只记账，不释放。 */
    }
}

int32 arkrtos_elf_running_in(uint32 space)
{
    return elf_slot_live(space);
}

int32 arkrtos_elf_running(void)
{
    uint32 i;

    for(i = 0u; i < elf_space_capacity(); i++)
    {
        if(elf_slot_live(i) != 0)
        {
            return 1;
        }
    }
    return 0;
}

int32 arkrtos_elf_space_count(void)
{
    return (int32)elf_space_capacity();
}

int32 arkrtos_elf_last_space(void)
{
    return s_elf_last;
}

/* T127：最近一次成功装载后镜像在窗口里的末尾（8 KB 对齐；0 = 还没装载过）。
 * Linux ABI 的动态档堆基点读它，不写死于 INTERP_BASE + INTERP_SIZE。 */
unsigned long arkrtos_elf_image_end(void)
{
    return s_elf_image_end;
}

int32 arkrtos_elf_info_space(uint32 space, arkrtos_elf_info_t *p_out)
{
    if(p_out == 0)
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    if(space >= (uint32)ELF_INST_MAX)
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    if(s_elf_info[space].task <= 0)
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    *p_out = s_elf_info[space];
    return ARKRTOS_ELF_OK;
}

#if (ARKRTOS_USE_EXIT_CODE == 1)
/* 只有「结果」这一层能跨实例回答；静态读数（entry/bytes/...）属于某一次
 * 装载的窗口，台账被占之后就不能冒充。所以清一份全 0 再填身份和码。 */
static void elf_info_clear(arkrtos_elf_info_t *p_out)
{
    p_out->entry         = 0ul;
    p_out->bytes         = 0u;
    p_out->segs          = 0u;
    p_out->argc          = 0u;
    p_out->sp            = 0ul;
    p_out->stack_size    = 0u;
    p_out->task          = 0;
    p_out->interp_base   = 0ul;
    p_out->interp_entry  = 0ul;
    p_out->dynamic       = 0u;
    p_out->upcall_base   = 0ul;
    p_out->stub_va       = 0ul;
    p_out->upcall_sp     = 0ul;
    p_out->exit_code      = 0;
    p_out->exit_code_set  = 0u;
    p_out->exit_by_signal = 0u;
    p_out->seq            = 0u;
}
#endif

int32 arkrtos_elf_result_info(uint32 space, int32 task_id, uint32 seq,
                              arkrtos_elf_info_t *p_out)
{
#if (ARKRTOS_USE_EXIT_CODE == 1)
    uint32 i;
    uint32 idx;

    if((p_out == 0) || (space >= (uint32)ELF_INST_MAX) || (task_id <= 0))
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }

    /* 台账还属于这一次：整份交回，静态读数也是准的。 */
    if((s_elf_info[space].task == task_id) &&
       (s_elf_info[space].seq == seq) &&
       (s_elf_info[space].exit_code_set != 0u))
    {
        *p_out = s_elf_info[space];
        return ARKRTOS_ELF_OK;
    }

    if(seq == 0u)
    {
        return ARKRTOS_ELF_ERR_PARAM;   /* 没有实例身份，无从认人 */
    }

    /* 从新往旧找：同一实例只会记一条，找到即是那一条。 */
    for(i = 0u; i < ELF_RESULT_HIST; i++)
    {
        idx = (s_result_next + ELF_RESULT_HIST - 1u - i) % ELF_RESULT_HIST;
        if((s_results[idx].seq == seq) &&
           (s_results[idx].space == space) &&
           (s_results[idx].task == task_id))
        {
            elf_info_clear(p_out);
            p_out->task          = task_id;
            p_out->seq           = seq;
            p_out->exit_code      = s_results[idx].code;
            p_out->exit_code_set  = 1u;
            p_out->exit_by_signal = (uint8)((s_results[idx].by_signal != 0u) ? 1u : 0u);
            return ARKRTOS_ELF_OK;
        }
    }

    return ARKRTOS_ELF_ERR_PARAM;       /* 还没上报，或已被环形表挤掉 */
#else
    (void)space;
    (void)task_id;
    (void)seq;
    (void)p_out;
    return ARKRTOS_ELF_ERR_PARAM;
#endif
}

int32 arkrtos_elf_info(arkrtos_elf_info_t *p_out)
{
    if((p_out == 0) || (s_elf_last < 0))
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    if(s_elf_info[s_elf_last].task <= 0)
    {
        return ARKRTOS_ELF_ERR_PARAM;
    }
    *p_out = s_elf_info[s_elf_last];
    return ARKRTOS_ELF_OK;
}

const char *arkrtos_elf_error_name(int32 rc)
{
    switch(rc)
    {
    case ARKRTOS_ELF_OK:            return "ok";
    case ARKRTOS_ELF_ERR_PARAM:     return "bad parameter";
    case ARKRTOS_ELF_ERR_FS:        return "cannot read file";
    case ARKRTOS_ELF_ERR_FORMAT:    return "not a static ELF executable";
    case ARKRTOS_ELF_ERR_ARCH:      return "wrong machine (need LoongArch)";
    case ARKRTOS_ELF_ERR_LAYOUT:    return "segment outside exec window";
    case ARKRTOS_ELF_ERR_NOMEM:     return "no task slot for the program";
    case ARKRTOS_ELF_ERR_BUSY:      return "exec window already in use";
    case ARKRTOS_ELF_ERR_SIGN:      return "missing or wrong signature tag (see tools/sign_payload.py)";
    case ARKRTOS_ELF_ERR_INTERP:    return "dynamic interpreter missing or unusable (PT_INTERP)";
    default:                        return "unknown";
    }
}

#endif /* ARKRTOS_USE_ELF */
