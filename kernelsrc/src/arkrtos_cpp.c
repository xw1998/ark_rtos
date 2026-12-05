/**
* @file arkrtos_cpp.c
* @brief C++ 运行期支撑：__cxa_* 符号、静态析构登记、静态 arena 堆与
*        operator new/delete。
* @details 头文件把「为什么需要这些符号」写清了（arkrtos_cpp.h）。这里只记
*          实现上的五条硬约定：
*
*          1. **停机路径不返回**。纯虚调用、new 分配失败、delete 收到不是本
*             arena 的指针：三种都是「代码走到了它不被允许的状态」。记一条
*             ARKRTOS_FAULT_CPPFAIL，打日志，然后关中断停住。让它们「返回
*             后继续跑」等于把一个已经证伪的前提留给了下一条指令。
*
*          2. **两套失败语义是分开的**。operator new 失败 = 停机（C++ 里
*             -fno-exceptions 下没有别的选择）；arkrtos_cpp_malloc 失败 =
*             返回 0（C 调用者要的就是可判）。同一个 arena，不同的失败行为，
*             不要合并。
*
*          3. **堆是静态的**。arena 在 .bss，大小链接期定死；块头 8 字节
*             （size + magic），负载 8 字节对齐；magic 区分「已分配 / 空闲」，
*             同时把重复 free 挡在写坏链表之前。归还时就地合并相邻空闲块。
*
*          4. **临界区用关中断**，不是原子 CAS。单核上这就是互斥；SMP 上
*             函数内静态对象的并发首次构造不在本模块的保证里（写进已知限制）。
*
*          5. **__cxa_guard_*** 用 0/1 两态、不等待。第二次 acquire 返回 0
*             表示「已经初始化过了」。真正的实现要「等待初始化完成」，那是
*             多任务并发首次构造才需要的语义，见第 4 条。
*
* @note 默认关。关档整文件编成空 TU（nm 查不到已定义全局符号）。
*/

#include "arkrtos_cpp.h"
#include "arkrtos_features.h"

#if (ARKRTOS_USE_CPP == 1)

#include "arkrtos_hal.h"      /* ARKRTOS_ENTER_CRITICAL / EXIT */
#include "arkrtos_task.h"     /* arkrtos_current_task_id（故障记录用） */
#include "arkrtos_fault.h"    /* ARKRTOS_FAULT_CPPFAIL */
#include "arkrtos_log.h"

/* ------------------------------------------------------------------
 * 停机
 * ------------------------------------------------------------------ */

/* 停机计数：写它有两个作用——让「死循环」不是编译器眼里的无尽循环
 * （C11 允许假定一个无副作用的循环会终止，于是整段被删掉），以及给
 * 调试器一个能改的断点值。 */
static volatile uint32 g_cpp_halt_count;

#if defined(ARKRTOS_CPP_HOST_TEST)
/* 宿主用例的注入缝：非空时代替停机（用例用 longjmp 跳出）。生产构建里
 * 这条符号不存在。 */
void (*arkrtos_cpp_host_panic_hook)(const char *why);
#endif

/**
* @brief 记一条 CPPFAIL 故障并停机（关中断，不返回）。
* @param why 停机原因（静态字符串，不打格式化：停机路径越短越好）
*/
static void cpp_fatal(const char *why)
{
    arkrtos_fault_record(ARKRTOS_FAULT_CPPFAIL, arkrtos_current_task_id);
    ARKRTOS_LOGE("CPP", "%s", why);

#if defined(ARKRTOS_CPP_HOST_TEST)
    if(arkrtos_cpp_host_panic_hook != 0)
    {
        arkrtos_cpp_host_panic_hook(why);
        return;
    }
#endif

    (void)ARKRTOS_ENTER_CRITICAL();
    for(;;)
    {
        g_cpp_halt_count++;
    }
}

/* ------------------------------------------------------------------
 * 静态析构登记（__cxa_atexit 的 C 入口）
 * ------------------------------------------------------------------ */

#if (ARKRTOS_CPP_ATEXIT_MAX > 0)

typedef struct
{
    void (*fn)(void *);
    void *arg;
} cpp_atexit_t;

static cpp_atexit_t g_cpp_atexit[ARKRTOS_CPP_ATEXIT_MAX];
static uint32 g_cpp_atexit_n;

int32 arkrtos_cpp_atexit(void (*fn)(void *), void *arg)
{
    int32 rc;
    uint32 st;

    if(fn == 0)
    {
        return ARKRTOS_CPP_ERR_PARAM;
    }

    st = ARKRTOS_ENTER_CRITICAL();
    if(g_cpp_atexit_n >= ARKRTOS_CPP_ATEXIT_MAX)
    {
        rc = ARKRTOS_CPP_ERR_FULL;
    }
    else
    {
        g_cpp_atexit[g_cpp_atexit_n].fn = fn;
        g_cpp_atexit[g_cpp_atexit_n].arg = arg;
        g_cpp_atexit_n++;
        rc = ARKRTOS_CPP_OK;
    }
    ARKRTOS_EXIT_CRITICAL(st);

    return rc;
}

uint32 arkrtos_cpp_atexit_pending(void)
{
    uint32 n;
    uint32 st;

    st = ARKRTOS_ENTER_CRITICAL();
    n = g_cpp_atexit_n;
    ARKRTOS_EXIT_CRITICAL(st);

    return n;
}

int32 arkrtos_cpp_run_atexit(void)
{
    void (*fn)(void *);
    void *arg;
    int32 ran = 0;
    uint32 st;

    /* 每条只跑一次：先把条目摘下来（临界区内），再在临界区外调用用户代码。
     * 析构函数里再登记新条目是允许的，下一轮循环会取到它。 */
    for(;;)
    {
        st = ARKRTOS_ENTER_CRITICAL();
        if(g_cpp_atexit_n == 0)
        {
            ARKRTOS_EXIT_CRITICAL(st);
            break;
        }
        g_cpp_atexit_n--;
        fn = g_cpp_atexit[g_cpp_atexit_n].fn;
        arg = g_cpp_atexit[g_cpp_atexit_n].arg;
        g_cpp_atexit[g_cpp_atexit_n].fn = 0;
        g_cpp_atexit[g_cpp_atexit_n].arg = 0;
        ARKRTOS_EXIT_CRITICAL(st);

        if(fn != 0)
        {
            fn(arg);
            ran++;
        }
    }

    return ran;
}

#else /* ARKRTOS_CPP_ATEXIT_MAX == 0 */

int32 arkrtos_cpp_atexit(void (*fn)(void *), void *arg)
{
    (void)fn;
    (void)arg;
    return ARKRTOS_CPP_ERR_OFF;
}

uint32 arkrtos_cpp_atexit_pending(void)
{
    return 0;
}

int32 arkrtos_cpp_run_atexit(void)
{
    return ARKRTOS_CPP_ERR_OFF;
}

#endif /* ARKRTOS_CPP_ATEXIT_MAX */

/* ------------------------------------------------------------------
 * 静态 arena 堆
 * ------------------------------------------------------------------ */

#if (ARKRTOS_CPP_HEAP_BYTES > 0)

#define CPP_ALIGN            (8u)

/* 块头。magic 兼任「已分配 / 空闲」标记：free 时先验 magic，重复 free 或
 * 「把别人的指针交给 delete」在写坏链表之前就被抓住。 */
#define CPP_MAGIC_ALLOC      (0xC5B1A110u)
#define CPP_MAGIC_FREE       (0xC5B1F4EEu)

typedef struct
{
    uint32 size;    /* 负载字节（8 的倍数） */
    uint32 magic;   /* CPP_MAGIC_ALLOC / CPP_MAGIC_FREE */
} cpp_blk_t;

/* arena：用 union 拿到 8 字节对齐，不依赖 __attribute__((aligned))。
 * 首个块头压在开头，负载从 arena + 8 起 —— 因为块头本身 8 字节，负载
 * 仍然是 8 字节对齐。 */
static union
{
    double align_d;
    void  *align_p;
    uint8  bytes[ARKRTOS_CPP_HEAP_BYTES];
} g_cpp_arena;

#define CPP_ARENA_BASE   ((uint8 *)g_cpp_arena.bytes)
#define CPP_ARENA_END    (CPP_ARENA_BASE + (ARKRTOS_CPP_HEAP_BYTES))

/* arena 的初始化不能靠全局构造函数：本模块存在的理由之一就是「构造器还没
 * 保证被调用」。所以第一次用到时惰性建块（调用者必须在临界区内）。*/
static uint8 g_cpp_heap_ready;

static void cpp_heap_init_locked(void)
{
    if(g_cpp_heap_ready == 0u)
    {
        cpp_blk_t *b = (cpp_blk_t *)(void *)CPP_ARENA_BASE;

        b->size = (uint32)ARKRTOS_CPP_HEAP_BYTES - (uint32)sizeof(cpp_blk_t);
        b->magic = CPP_MAGIC_FREE;
        g_cpp_heap_ready = 1u;
    }
}

static cpp_blk_t *cpp_first_blk(void)
{
    return (cpp_blk_t *)(void *)CPP_ARENA_BASE;
}

static uint8 *cpp_payload(cpp_blk_t *b)
{
    return (uint8 *)b + sizeof(cpp_blk_t);
}

static cpp_blk_t *cpp_next_blk(cpp_blk_t *b)
{
    return (cpp_blk_t *)(void *)(cpp_payload(b) + b->size);
}

static int32 cpp_blk_is_last(cpp_blk_t *b)
{
    return (cpp_payload(b) + b->size) >= CPP_ARENA_END;
}

/* 调用者必须在临界区内。合并相邻空闲块（一遍足够：链上每对相邻块只可能
 * 因为「刚刚有块被归还」而形成新的可合并对，而这一遍是从头走到尾的）。 */
static void cpp_coalesce_locked(void)
{
    cpp_blk_t *b = cpp_first_blk();

    while(!cpp_blk_is_last(b))
    {
        cpp_blk_t *n = cpp_next_blk(b);

        if((b->magic == CPP_MAGIC_FREE) && (n->magic == CPP_MAGIC_FREE))
        {
            b->size += (uint32)sizeof(cpp_blk_t) + n->size;
            continue;    /* 同一位置再试：可能连着三个空闲块 */
        }
        b = n;
    }
}

void *arkrtos_cpp_malloc(uint32 bytes)
{
    cpp_blk_t *b;
    uint32 need;
    uint32 st;
    void *out = 0;

    /* 0 字节按 1 字节分配（new 的语义），但对齐后仍是 8。 */
    need = (bytes == 0u) ? CPP_ALIGN : ((bytes + (CPP_ALIGN - 1u)) & ~(CPP_ALIGN - 1u));

    st = ARKRTOS_ENTER_CRITICAL();
    cpp_heap_init_locked();
    b = cpp_first_blk();
    for(;;)
    {
        if((b->magic == CPP_MAGIC_FREE) && (b->size >= need))
        {
            /* 余量够放一个新块头 + 最小负载时才切分，否则整块给出去：
             * 切出一个「头比身子还大」的碎块只会让下次分配更慢。 */
            if(b->size >= (need + (uint32)sizeof(cpp_blk_t) + CPP_ALIGN))
            {
                cpp_blk_t *n = (cpp_blk_t *)(void *)(cpp_payload(b) + need);

                n->size = b->size - need - (uint32)sizeof(cpp_blk_t);
                n->magic = CPP_MAGIC_FREE;
                b->size = need;
            }
            b->magic = CPP_MAGIC_ALLOC;
            out = cpp_payload(b);
            break;
        }

        if(cpp_blk_is_last(b))
        {
            break;
        }
        b = cpp_next_blk(b);
    }
    ARKRTOS_EXIT_CRITICAL(st);

    return out;
}

void arkrtos_cpp_free(void *ptr)
{
    cpp_blk_t *b;
    uint32 st;

    if(ptr == 0)
    {
        return;
    }

    b = (cpp_blk_t *)(void *)((uint8 *)ptr - sizeof(cpp_blk_t));

    st = ARKRTOS_ENTER_CRITICAL();
    cpp_heap_init_locked();
    if(b->magic != CPP_MAGIC_ALLOC)
    {
        ARKRTOS_EXIT_CRITICAL(st);
        cpp_fatal("delete: block not from this arena (double free?)");
        return;
    }
    b->magic = CPP_MAGIC_FREE;
    cpp_coalesce_locked();
    ARKRTOS_EXIT_CRITICAL(st);
}

int32 arkrtos_cpp_heap_info(uint32 *total, uint32 *used, uint32 *max_free)
{
    cpp_blk_t *b;
    uint32 st;
    uint32 u = 0;
    uint32 biggest = 0;

    st = ARKRTOS_ENTER_CRITICAL();
    cpp_heap_init_locked();
    b = cpp_first_blk();
    for(;;)
    {
        if(b->magic == CPP_MAGIC_ALLOC)
        {
            u += b->size + (uint32)sizeof(cpp_blk_t);
        }
        else if(b->size > biggest)
        {
            biggest = b->size;
        }

        if(cpp_blk_is_last(b))
        {
            break;
        }
        b = cpp_next_blk(b);
    }
    ARKRTOS_EXIT_CRITICAL(st);

    if(total != 0)
    {
        *total = (uint32)ARKRTOS_CPP_HEAP_BYTES;
    }
    if(used != 0)
    {
        *used = u;
    }
    if(max_free != 0)
    {
        *max_free = biggest;
    }
    return ARKRTOS_CPP_OK;
}

uint32 arkrtos_cpp_heap_used(void)
{
    uint32 used = 0;

    (void)arkrtos_cpp_heap_info(0, &used, 0);
    return used;
}

#else /* ARKRTOS_CPP_HEAP_BYTES == 0 */

void *arkrtos_cpp_malloc(uint32 bytes)
{
    (void)bytes;
    return 0;
}

void arkrtos_cpp_free(void *ptr)
{
    (void)ptr;
}

int32 arkrtos_cpp_heap_info(uint32 *total, uint32 *used, uint32 *max_free)
{
    (void)total;
    (void)used;
    (void)max_free;
    return ARKRTOS_CPP_ERR_OFF;
}

uint32 arkrtos_cpp_heap_used(void)
{
    return 0;
}

#endif /* ARKRTOS_CPP_HEAP_BYTES */

/* ------------------------------------------------------------------
 * C++ ABI 符号
 * ------------------------------------------------------------------ */

/* 这几个是 Itanium C++ ABI 规定的外部符号，定义在下面；先给出原型，一是
 * -Wmissing-prototypes 要求「有定义就得有声明」，二是这些签名必须与 ABI
 * 一字不差（写成别的形状编译器也不会告诉你）。 */
void  __cxa_pure_virtual(void);
int   __cxa_atexit(void (*fn)(void *), void *arg, void *dso);
void  __cxa_finalize(void *dso);
int   __cxa_guard_acquire(long long *guard);
void  __cxa_guard_release(long long *guard);
void  __cxa_guard_abort(long long *guard);

/* 纯虚调用：走到了不该到的状态。 */
void __cxa_pure_virtual(void)
{
    cpp_fatal("pure virtual call");
}

/* 全局析构目标（Itanium C++ ABI）：__cxa_atexit 的第三个参数。本仓只有一个
 * 镜像，没有 DSO，取自身地址是 libsupc++ 的常规写法。 */
void *__dso_handle = (void *)&__dso_handle;

int __cxa_atexit(void (*fn)(void *), void *arg, void *dso)
{
    (void)dso;
    return (int)arkrtos_cpp_atexit(fn, arg);
}

void __cxa_finalize(void *dso)
{
    /* 单镜像：dso 为 0 或 __dso_handle 都表示「全部」；其它值忽略（没有
     * 可卸载的 DSO，也就没有「只终结这一个」的语义）。 */
    if((dso == 0) || (dso == (void *)&__dso_handle))
    {
        (void)arkrtos_cpp_run_atexit();
    }
}

/* 函数内静态对象的初始化保护。0 = 未初始化，非 0 = 已开始/已完成。
 * 单核关中断实现，不等待（见文件头第 4、5 条）。 */
int __cxa_guard_acquire(long long *guard)
{
    int ret;
    uint32 st;

    if(guard == 0)
    {
        cpp_fatal("null guard variable");
        return 0;
    }

    st = ARKRTOS_ENTER_CRITICAL();
    if(*guard == 0)
    {
        *guard = 1;
        ret = 1;
    }
    else
    {
        ret = 0;
    }
    ARKRTOS_EXIT_CRITICAL(st);

    return ret;
}

void __cxa_guard_release(long long *guard)
{
    /* acquire 已经把它置成 1；这里留空是为了「不写得更多」。 */
    (void)guard;
}

void __cxa_guard_abort(long long *guard)
{
    uint32 st;

    if(guard == 0)
    {
        return;
    }

    /* 构造抛异常时回到「未初始化」，下次再试。本仓 -fno-exceptions，正常
     * 构建里这条不会被调用；留着是因为它属于 ABI 的一部分，缺了它一旦有
     * 人给单个 TU 打开异常就是链接错误。 */
    st = ARKRTOS_ENTER_CRITICAL();
    *guard = 0;
    ARKRTOS_EXIT_CRITICAL(st);
}

/* ---- operator new / delete ----
 *
 * 这六个名字是 Itanium C++ ABI 的**外部符号名**，不是普通的 C 标识符，所以
 * 落地有两条路径，按编译器能力二选一：
 *
 *   * GCC / clang（宿主、LA64、RV32、armclang）：用 `__asm__("_Znwm")` 把
 *     一个 C 函数改名过去。`operator new(size_t)` 在 LP64 上是 `_Znwm`
 *     （m = unsigned long），在 ILP32 上是 `_Znwj`（j = unsigned int）。
 *   * ARM Compiler 5（armcc5）/ IAR：不支持 asm 标签，但 C 标识符允许
 *     前导下划线与大小写混合，于是直接把函数**定义成** `_Znwj` 这样的名字
 *     ——编出来的外部符号和 asm 标签那条路一模一样。这不是「支持不了所以
 *     缺席」，是换一种写法给出同一个 ABI。
 *
 * 两条路径的实现体是同一份 `cpp_heap_alloc()`，包装层只负责「符号叫什么」，
 * 语义上没有分叉。
 *
 * 只提供**抛出版本**：-fno-exceptions 下调用方本来就不处理异常，失败停机
 * 是唯一说得通的语义。nothrow 变体（`_ZnwmRKSt9nothrow_t`）需要 std::nothrow
 * 对象，属于 libstdc++；本模块不提供，文档写明。
 */
#if (ARKRTOS_CPP_HEAP_BYTES > 0)

#if defined(_LP64) || defined(__LP64__) || \
    (defined(__SIZEOF_SIZE_T__) && (__SIZEOF_SIZE_T__ == 8))
typedef unsigned long cpp_size_t;
#define CPP_SYM_NEW      _Znwm
#define CPP_SYM_NEWA     _Znam
#define CPP_SYM_DEL      _ZdlPv
#define CPP_SYM_DELA     _ZdaPv
#define CPP_SYM_DELSZ    _ZdlPvm
#define CPP_SYM_DELASZ   _ZdaPvm
#else
typedef unsigned int cpp_size_t;
#define CPP_SYM_NEW      _Znwj
#define CPP_SYM_NEWA     _Znaj
#define CPP_SYM_DEL      _ZdlPv
#define CPP_SYM_DELA     _ZdaPv
/* 带尺寸的 delete 在 ILP32 上是 (void*, unsigned int) —— 尺寸形参同样是
 * size_t，所以结尾是 j 不是 m。写错的名字链接期才会暴露（RV32 首次构建
 * 就是这样抓到的：`undefined reference to operator delete(void*, unsigned int)`）。 */
#define CPP_SYM_DELSZ    _ZdlPvj
#define CPP_SYM_DELASZ   _ZdaPvj
#endif

/* 唯一实现体：分配失败即停机——-fno-exceptions 下没有第二条路可走。 */
static void *cpp_heap_alloc(cpp_size_t n, const char *what)
{
    void *p = arkrtos_cpp_malloc((uint32)n);

    if(p == 0)
    {
        cpp_fatal(what);
    }
    return p;
}

#if defined(__GNUC__) || defined(__clang__)

/* 两级字符串化：先把 CPP_SYM_NEW 展开成 `_Znwm`，再变成字符串字面量。
 * 单级 `#x` 会因为 `#` 抑制参数展开而得到 "CPP_SYM_NEW"。 */
#define CPP_STR_(x)     #x
#define CPP_STR(x)      CPP_STR_(x)
#define CPP_ABI_NAME(s) __asm__(CPP_STR(s))

void *cpp_op_new(cpp_size_t n) CPP_ABI_NAME(CPP_SYM_NEW);
void *cpp_op_new_array(cpp_size_t n) CPP_ABI_NAME(CPP_SYM_NEWA);
void  cpp_op_delete(void *p) CPP_ABI_NAME(CPP_SYM_DEL);
void  cpp_op_delete_array(void *p) CPP_ABI_NAME(CPP_SYM_DELA);
void  cpp_op_delete_sz(void *p, cpp_size_t n) CPP_ABI_NAME(CPP_SYM_DELSZ);
void  cpp_op_delete_array_sz(void *p, cpp_size_t n) CPP_ABI_NAME(CPP_SYM_DELASZ);

void *cpp_op_new(cpp_size_t n)
{
    return cpp_heap_alloc(n, "operator new: out of C++ heap");
}

void *cpp_op_new_array(cpp_size_t n)
{
    return cpp_heap_alloc(n, "operator new[]: out of C++ heap");
}

void cpp_op_delete(void *p)
{
    arkrtos_cpp_free(p);
}

void cpp_op_delete_array(void *p)
{
    arkrtos_cpp_free(p);
}

/* C++14 带大小的 delete：GCC 在 -std=c++14 下会发这条调用。大小参数用不上
 * （块头记着），但符号必须在，否则「只用了 delete」的 TU 也链接不过。 */
void cpp_op_delete_sz(void *p, cpp_size_t n)
{
    (void)n;
    arkrtos_cpp_free(p);
}

void cpp_op_delete_array_sz(void *p, cpp_size_t n)
{
    (void)n;
    arkrtos_cpp_free(p);
}

#else /* armcc5 / IAR：不支持 asm 标签，标识符本身就是修饰名 */

void *CPP_SYM_NEW(cpp_size_t n)
{
    return cpp_heap_alloc(n, "operator new: out of C++ heap");
}

void *CPP_SYM_NEWA(cpp_size_t n)
{
    return cpp_heap_alloc(n, "operator new[]: out of C++ heap");
}

void CPP_SYM_DEL(void *p)
{
    arkrtos_cpp_free(p);
}

void CPP_SYM_DELA(void *p)
{
    arkrtos_cpp_free(p);
}

void CPP_SYM_DELSZ(void *p, cpp_size_t n)
{
    (void)n;
    arkrtos_cpp_free(p);
}

void CPP_SYM_DELASZ(void *p, cpp_size_t n)
{
    (void)n;
    arkrtos_cpp_free(p);
}

#endif /* __GNUC__ || __clang__ */

#endif /* ARKRTOS_CPP_HEAP_BYTES > 0 */

#endif /* ARKRTOS_USE_CPP */
