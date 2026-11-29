/**
* @file test_cpp_host.c
* @brief C++ 运行期（arkrtos_cpp.c）的宿主用例
* @details 被测的是「C++ 代码在本内核上链接并运行时，缺的那几个符号」。
*          宿主用例钉住的不是「能编过」，而是四处会静默错的地方：
*
*            - **失败语义分叉**：operator new 失败必须停机（-fno-exceptions
*              下没有别的选择），arkrtos_cpp_malloc 失败必须返回 0（C 调用
*              者要的是可判）。两者共用同一块 arena，混了就是「C 侧看到一个
*              永远不返回的分配器」或者「C++ 侧拿到空指针去解引用」。
*            - **delete 收到不是本 arena 的指针**：重复 free / 交错指针必须
*              被 magic 挡在写坏链表之前，而不是悄悄改一块不属于它的内存。
*            - **相邻空闲块合并**：不合并的话长跑之后最大块会掉到「还没用
*              多少就再也分不出来」，这种退化只有在反复分配/归还之后才看得见。
*            - **析构登记是逆序、只跑一次、满了报 FULL**：把「满了就悄悄丢
*              一条」放过，等于说「这个静态对象的析构被跳过了」而没人知道。
*
*          停机路径用一个钩子（ARKRTOS_CPP_HOST_TEST）接出来：longjmp 回用例，
*          证明「记了 CPPFAIL、打了 error 日志、没有再往下走」。生产构建里
*          没有这个指针，也没有这个用例。
*/

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdlib.h>   /* exit：没包在 EXPECT_PANIC 里的停机当场退出 */

#include "arkrtos_cpp.h"
#include "arkrtos_features.h"
#include "arkrtos_log.h"
#include "arkrtos_fault.h"   /* ARKRTOS_FAULT_CPPFAIL */

#if (ARKRTOS_USE_CPP == 1)

/* ---------------- 断言 ---------------- */

static int g_checks;
static int g_fails;

static void ck_u(unsigned long got, unsigned long want, const char *what)
{
    g_checks++;
    if(got != want)
    {
        g_fails++;
        printf("FAIL: %s (got %lu want %lu)\n", what, got, want);
    }
}

#if (ARKRTOS_CPP_HEAP_BYTES > 0)
static void ck_ge(unsigned long got, unsigned long floor, const char *what)
{
    g_checks++;
    if(got < floor)
    {
        g_fails++;
        printf("FAIL: %s (got %lu want >= %lu)\n", what, got, floor);
    }
}
#endif

static void ck_true(int cond, const char *what)
{
    g_checks++;
    if(!cond)
    {
        g_fails++;
        printf("FAIL: %s\n", what);
    }
}

/* ---------------- 桩 ---------------- */

int32 arkrtos_current_task_id;

static uint32 g_fault_cppfail;

void arkrtos_fault_record(uint32 type, int32 task_id)
{
    (void)task_id;
    if(type == (uint32)ARKRTOS_FAULT_CPPFAIL)
    {
        g_fault_cppfail++;
    }
}

static uint32 g_log_errors;

uint32 arkrtos_log_get_level(void)
{
    return (uint32)ARKRTOS_LOG_ERROR;
}

void arkrtos_log_emit(uint32 level, const char *tag, uint32 line, const char *msg)
{
    (void)tag;
    (void)line;
    (void)msg;
    if(level == (uint32)ARKRTOS_LOG_ERROR)
    {
        g_log_errors++;
    }
}

uint32 arkrtos_port_enter_critical(void)
{
    return 0u;
}

void arkrtos_port_exit_critical(uint32 state)
{
    (void)state;
}

/* ---------------- 停机钩子 ---------------- */

/* 模块定义、用例赋值（生产构建里没有这个符号）。 */
extern void (*arkrtos_cpp_host_panic_hook)(const char *why);

static jmp_buf g_panic_jmp;
static int     g_panicked;
static int     g_expect_armed;   /* 只有 EXPECT_PANIC 里面才允许 longjmp */
static char    g_panic_why[96];

static void on_panic(const char *why)
{
    /* longjmp 到一个已经返回的栈帧是未定义行为。所以「没包在 EXPECT_PANIC
     * 里的停机」必须当场死掉，而不是跳回去把现场读成另一个用例的读数 ——
     * 那正是本用例第一次写错时发生的事：填满堆的循环里调 new，第八次停机
     * 跳回了上一个用例的 setjmp 点，把一个失败读成了「计数不对」。 */
    if(g_expect_armed == 0)
    {
        fprintf(stderr, "UNEXPECTED HALT: %s\n", (why != 0) ? why : "(null)");
        exit(2);
    }

    g_panicked++;
    if(why != 0)
    {
        (void)snprintf(g_panic_why, sizeof(g_panic_why), "%s", why);
    }
    longjmp(g_panic_jmp, 1);
}

/* 跑一段「预期会停机」的代码：返回非 0 表示真的停了。 */
#define EXPECT_PANIC(stmt)                                   \
    do {                                                     \
        g_panicked = 0;                                      \
        g_panic_why[0] = '\0';                               \
        if(setjmp(g_panic_jmp) == 0)                         \
        {                                                    \
            g_expect_armed = 1;                              \
            stmt;                                            \
            g_expect_armed = 0;                              \
            ck_true(0, "expected a halt, code continued");   \
        }                                                    \
        else                                                 \
        {                                                    \
            g_expect_armed = 0;                              \
            ck_true(1, "halted as expected");                \
        }                                                    \
    } while(0)

/* ---------------- 用例 ---------------- */

#if (ARKRTOS_CPP_HEAP_BYTES > 0)

static void case_heap_basic(void)
{
    uint32 total = 0;
    uint32 used = 0;
    uint32 maxfree = 0;
    void  *a;
    void  *b;

    ck_u((unsigned long)arkrtos_cpp_heap_info(&total, &used, &maxfree),
         (unsigned long)ARKRTOS_CPP_OK, "heap_info returns OK");
    ck_u(total, (unsigned long)ARKRTOS_CPP_HEAP_BYTES, "heap total = arena size");
    ck_u(used, 0u, "heap starts empty");
    ck_ge(maxfree, (unsigned long)ARKRTOS_CPP_HEAP_BYTES - 8u, "one free block covers the arena");

    /* 全空输出是合法的：调用者只关心其中一项时不用造三个变量。 */
    ck_u((unsigned long)arkrtos_cpp_heap_info(0, 0, 0),
         (unsigned long)ARKRTOS_CPP_OK, "heap_info(NULL,NULL,NULL) still OK");

    a = arkrtos_cpp_malloc(16);
    b = arkrtos_cpp_malloc(24);
    ck_true(a != 0, "malloc(16)");
    ck_true(b != 0, "malloc(24)");
    ck_u((unsigned long)((uintptr_t)a % 8u), 0u, "block is 8-byte aligned");
    ck_u((unsigned long)((uintptr_t)b % 8u), 0u, "second block is 8-byte aligned");
    ck_u(arkrtos_cpp_heap_used(), 16u + 8u + 24u + 8u, "used counts both headers");

    arkrtos_cpp_free(a);
    ck_u(arkrtos_cpp_heap_used(), 24u + 8u, "free takes the block out of used");

    arkrtos_cpp_free(b);
    ck_u(arkrtos_cpp_heap_used(), 0u, "heap empty again");
    (void)arkrtos_cpp_heap_info(0, 0, &maxfree);
    ck_ge(maxfree, (unsigned long)ARKRTOS_CPP_HEAP_BYTES - 8u,
          "free blocks merged back into one big block");

    arkrtos_cpp_free(0);   /* 空指针 free 是合法空操作 */
    ck_true(1, "free(NULL) is a no-op");
}

static void case_heap_coalesce(void)
{
    /* 7 块 64B 正好填满 512B 的 arena（每块 64 负载 + 8 块头 = 72，7*72=504，
     * 再 8 字节是首块头：504+8=512）。填满是为了**没有尾部空闲块**干扰读数：
     * 只要还剩一块大的空闲尾巴，max_free 永远是它，合并有没有发生都看不出来。 */
    void *b[7];
    uint32 maxfree = 0;
    int i;

    for(i = 0; i < 7; i++)
    {
        b[i] = arkrtos_cpp_malloc(64);
        ck_true(b[i] != 0, "7 x 64B fill the arena exactly");
    }
    {
        void *q = arkrtos_cpp_malloc(64);

        ck_true(q == 0, "arena is full");
    }

    /* 先还中间那块：左右都还占用，不该合并。 */
    arkrtos_cpp_free(b[1]);
    (void)arkrtos_cpp_heap_info(0, 0, &maxfree);
    ck_u(maxfree, 64u, "middle block is 64B, no neighbour to merge with");

    /* 再还左边那块：两块相邻且都空闲，必须合并成 136。 */
    arkrtos_cpp_free(b[0]);
    (void)arkrtos_cpp_heap_info(0, 0, &maxfree);
    ck_u(maxfree, 64u + 8u + 64u, "left block merged with the free block after it");

    /* 再还它的右邻：三块连成一片。 */
    arkrtos_cpp_free(b[2]);
    (void)arkrtos_cpp_heap_info(0, 0, &maxfree);
    ck_u(maxfree, (64u + 8u) * 3u - 8u, "three neighbours merged into one block");

    for(i = 3; i < 7; i++)
    {
        arkrtos_cpp_free(b[i]);
    }
    (void)arkrtos_cpp_heap_info(0, 0, &maxfree);
    ck_u(maxfree, (unsigned long)ARKRTOS_CPP_HEAP_BYTES - 8u,
         "everything merged back to one block");
}

static void case_heap_exhaust(void)
{
    void *p[16];
    int   n = 0;
    int   i;

    while((n < (int)(sizeof(p) / sizeof(p[0]))) && ((p[n] = arkrtos_cpp_malloc(32)) != 0))
    {
        n++;
    }
    ck_true(n > 0, "some 32B blocks fit");
    ck_true(n < (int)(sizeof(p) / sizeof(p[0])), "arena eventually runs out");
    {
        void *q = arkrtos_cpp_malloc(32);

        ck_true(q == 0, "malloc returns 0 when exhausted (it must NOT halt)");
    }

    for(i = 0; i < n; i++)
    {
        arkrtos_cpp_free(p[i]);
    }
    ck_u(arkrtos_cpp_heap_used(), 0u, "all blocks returned");
}

static void case_heap_no_split_tail(void)
{
    void *big;
    void *tiny;

    /* 余量不够「块头 + 最小负载」时整块给出，不切碎。 */
    big = arkrtos_cpp_malloc(ARKRTOS_CPP_HEAP_BYTES - 16u);
    ck_true(big != 0, "almost-whole arena allocated");
    tiny = arkrtos_cpp_malloc(8);
    ck_u((unsigned long)tiny, 0u, "no room left for a second block");
    arkrtos_cpp_free(big);
    ck_u(arkrtos_cpp_heap_used(), 0u, "arena empty again");
}

static void case_free_foreign(void)
{
    /* 块头 magic 不认：重复 free 必须停机，而不是把链表改成环。 */
    void *a = arkrtos_cpp_malloc(16);

    g_fault_cppfail = 0;
    g_log_errors = 0;
    ck_true(a != 0, "alloc for double-free probe");
    arkrtos_cpp_free(a);
    EXPECT_PANIC(arkrtos_cpp_free(a));
    ck_true(strstr(g_panic_why, "not from this arena") != 0,
            "double free names its reason");
    ck_u(g_fault_cppfail, 1u, "double free recorded one CPPFAIL");
    ck_u(g_log_errors, 1u, "double free logged one error");
}

#endif /* ARKRTOS_CPP_HEAP_BYTES > 0 */

/* ---- operator new / delete：符号名按 ABI 来，用例按 asm 标签声明 ---- */

#if (ARKRTOS_CPP_HEAP_BYTES > 0)

#if defined(__SIZEOF_SIZE_T__) && (__SIZEOF_SIZE_T__ == 8)
void *t_op_new(unsigned long n) __asm__("_Znwm");
void  t_op_delete(void *p) __asm__("_ZdlPv");
void  t_op_delete_sz(void *p, unsigned long n) __asm__("_ZdlPvm");
#else
/* ILP32 上尺寸形参同样是 size_t = unsigned int，所以带尺寸 delete 的
 * 修饰名结尾是 j 不是 m（_ZdlPvj）。这里一度写成 _ZdlPvm，与
 * arkrtos_cpp.c 同一个错法，两边自洽所以 32 位宿主上一直没暴露 ——
 * RV32 首次构建才把它逼出来（见 docs/C++支持.md §5）。 */
void *t_op_new(unsigned int n) __asm__("_Znwj");
void  t_op_delete(void *p) __asm__("_ZdlPv");
void  t_op_delete_sz(void *p, unsigned int n) __asm__("_ZdlPvj");
#endif

static void case_operator_new(void)
{
    void  *p;
    void  *hold[16];
    uint32 used_empty = arkrtos_cpp_heap_used();
    uint32 cap;
    uint32 i;

    g_fault_cppfail = 0;
    g_log_errors = 0;
    p = t_op_new(40);
    ck_true(p != 0, "operator new returns a block");
    ck_u(arkrtos_cpp_heap_used(), used_empty + 40u + 8u, "new charged the heap");

    /* C++14 的 sized delete 与普通 delete 落到同一处：块头记着大小。 */
    t_op_delete_sz(p, 40);
    ck_u(arkrtos_cpp_heap_used(), used_empty, "sized delete released it");

    /* 再分配一块，用普通 delete 归还：两条路径都必须真的释放。 */
    p = t_op_new(8);
    ck_true(p != 0, "operator new again");
    t_op_delete(p);
    ck_u(arkrtos_cpp_heap_used(), used_empty, "delete released it");

    /* 填满 arena 后 new 必须停机，不能返回空。
     * 注意这里**不能**写「一直 new 到返回 0」：new 永远不返回 0，循环条件
     * 永远等不到——第一次 OOM 就是停机。所以按容量先算好块数。 */
    cap = ((uint32)ARKRTOS_CPP_HEAP_BYTES - 8u) / (64u + 8u);
    ck_true(cap > 0u, "arena holds at least one 64B block");
    ck_true(cap <= (uint32)(sizeof(hold) / sizeof(hold[0])), "capacity fits the probe array");

    for(i = 0; i < cap; i++)
    {
        hold[i] = t_op_new(64);
        ck_true(hold[i] != 0, "new fills the arena up to its capacity");
    }

    EXPECT_PANIC((void)t_op_new(64));
    ck_true(strstr(g_panic_why, "out of C++ heap") != 0, "OOM halt names the heap");
    ck_u(g_fault_cppfail, 1u, "OOM recorded one CPPFAIL");
    ck_u(g_log_errors, 1u, "OOM logged one error");

    for(i = 0; i < cap; i++)
    {
        t_op_delete(hold[i]);
    }
    ck_u(arkrtos_cpp_heap_used(), used_empty, "arena empty after releasing the fill");
}

#endif /* ARKRTOS_CPP_HEAP_BYTES > 0 */

/* ---- 析构登记 ---- */

static int g_dtor_order[8];
static int g_dtor_n;

static void dtor_mark(void *arg)
{
    if(g_dtor_n < 8)
    {
        g_dtor_order[g_dtor_n] = (int)(intptr_t)arg;
        g_dtor_n++;
    }
}

#if (ARKRTOS_CPP_ATEXIT_MAX > 0)

static void case_atexit(void)
{
    int      i;
    int32    rc;

    g_dtor_n = 0;
    ck_u(arkrtos_cpp_atexit_pending(), 0u, "no pending dtor at start");

    for(i = 1; i <= (int)ARKRTOS_CPP_ATEXIT_MAX; i++)
    {
        rc = arkrtos_cpp_atexit(dtor_mark, (void *)(intptr_t)i);
        ck_u((unsigned long)rc, (unsigned long)ARKRTOS_CPP_OK, "register dtor");
    }
    ck_u(arkrtos_cpp_atexit_pending(), (unsigned long)ARKRTOS_CPP_ATEXIT_MAX,
         "table is full");

    rc = arkrtos_cpp_atexit(dtor_mark, (void *)(intptr_t)99);
    ck_u((unsigned long)rc, (unsigned long)ARKRTOS_CPP_ERR_FULL,
         "one more registration is refused, not dropped");
    ck_u((unsigned long)(uint32)arkrtos_cpp_atexit(0, 0),
         (unsigned long)(uint32)ARKRTOS_CPP_ERR_PARAM,
         "null dtor refused");

    rc = arkrtos_cpp_run_atexit();
    ck_u((unsigned long)rc, (unsigned long)ARKRTOS_CPP_ATEXIT_MAX, "all dtors ran");
    ck_u((unsigned long)g_dtor_n, (unsigned long)ARKRTOS_CPP_ATEXIT_MAX, "each dtor ran once");

    /* 逆序：最后登记的（99 被拒，所以是 MAX）先跑。 */
    for(i = 0; i < (int)ARKRTOS_CPP_ATEXIT_MAX; i++)
    {
        ck_u((unsigned long)g_dtor_order[i],
             (unsigned long)((int)ARKRTOS_CPP_ATEXIT_MAX - i), "dtors run in reverse order");
    }

    ck_u((unsigned long)arkrtos_cpp_run_atexit(), 0u, "second run is a no-op");
    ck_u(arkrtos_cpp_atexit_pending(), 0u, "table empty after run");
}

#endif /* ARKRTOS_CPP_ATEXIT_MAX > 0 */

#if (ARKRTOS_CPP_ATEXIT_MAX > 0)

static void case_cxa_atexit(void)
{
    /* C++ 编译器发的是这三个符号；用真的外部名字调一次，证明名字对得上。 */
    extern int  __cxa_atexit(void (*fn)(void *), void *arg, void *dso);
    extern void __cxa_finalize(void *dso);

    g_dtor_n = 0;
    ck_true(__cxa_atexit(dtor_mark, (void *)(intptr_t)7, 0) == 0,
            "__cxa_atexit registers through the C table");
    ck_u(arkrtos_cpp_atexit_pending(), 1u, "one pending after __cxa_atexit");
    __cxa_finalize(0);
    ck_u((unsigned long)g_dtor_n, 1u, "__cxa_finalize ran it");
    ck_u((unsigned long)g_dtor_order[0], 7u, "the right dtor ran");

    /* 不是 __dso_handle 的 dso 表示「只终结那个 DSO」；单镜像没有可终结的，
     * 必须什么都不做。 */
    g_dtor_n = 0;
    (void)arkrtos_cpp_atexit(dtor_mark, (void *)(intptr_t)8);
    {
        extern void *__dso_handle;
        int local_dummy = 0;

        __cxa_finalize(&local_dummy);
        ck_u(arkrtos_cpp_atexit_pending(), 1u, "foreign dso ignored");
        __cxa_finalize(&__dso_handle);
        ck_u((unsigned long)g_dtor_n, 1u, "own dso finalizes everything");
    }
}

#else /* ARKRTOS_CPP_ATEXIT_MAX == 0 */

static void case_cxa_atexit(void)
{
    extern int  __cxa_atexit(void (*fn)(void *), void *arg, void *dso);
    extern void __cxa_finalize(void *dso);

    /* 表容量 0：登记必须明确报 OFF，而不是「登记成功但永远不跑」。
     * 这两条符号仍然存在（ABI 的一部分），所以只用了静态对象的 TU 照样能
     * 链接；只是析构不会登记。 */
    g_dtor_n = 0;
    ck_u((unsigned long)__cxa_atexit(dtor_mark, (void *)(intptr_t)7, 0),
         (unsigned long)ARKRTOS_CPP_ERR_OFF, "__cxa_atexit reports OFF with no table");
    ck_u(arkrtos_cpp_atexit_pending(), 0u, "nothing pending");
    ck_u((unsigned long)arkrtos_cpp_run_atexit(), (unsigned long)ARKRTOS_CPP_ERR_OFF,
         "run_atexit reports OFF with no table");
    __cxa_finalize(0);
    ck_u((unsigned long)g_dtor_n, 0u, "finalize runs nothing");
}

#endif /* ARKRTOS_CPP_ATEXIT_MAX */

static void case_pure_virtual(void)
{
    extern void __cxa_pure_virtual(void);

    g_fault_cppfail = 0;
    g_log_errors = 0;
    EXPECT_PANIC(__cxa_pure_virtual());
    ck_true(strstr(g_panic_why, "pure virtual") != 0, "pure virtual names its reason");
}

static void case_guard(void)
{
    extern int  __cxa_guard_acquire(long long *g);
    extern void __cxa_guard_release(long long *g);
    extern void __cxa_guard_abort(long long *g);
    long long g = 0;

    ck_u((unsigned long)__cxa_guard_acquire(&g), 1u, "first acquire wins");
    __cxa_guard_release(&g);
    ck_u((unsigned long)__cxa_guard_acquire(&g), 0u, "second acquire is refused");
    ck_u((unsigned long)g, 1u, "guard stays initialized");

    /* abort 把它放回「未初始化」：构造中途失败，下次还要再试。 */
    {
        long long h = 0;

        ck_u((unsigned long)__cxa_guard_acquire(&h), 1u, "acquire on fresh guard");
        __cxa_guard_abort(&h);
        ck_u((unsigned long)h, 0u, "abort resets the guard");
        ck_u((unsigned long)__cxa_guard_acquire(&h), 1u, "acquire wins again after abort");
    }

    EXPECT_PANIC(__cxa_guard_acquire(0));
    __cxa_guard_abort(0);   /* 空指针 abort 是空操作 */
    ck_true(1, "guard(NULL) abort is a no-op");
}

#if (ARKRTOS_CPP_HEAP_BYTES == 0)

/* 堆大小为 0 的档：三个入口必须是**可判的 OFF**，不是「返回 0 当作成功」。
 * 一个 C 调用者拿到 0 会以为「这块是空的」，而实际是「这个构建没有堆」。 */
static void case_heap_off(void)
{
    uint32 total = 0xFFFFu;
    uint32 used  = 0xFFFFu;
    uint32 maxf  = 0xFFFFu;

    {
        void *q = arkrtos_cpp_malloc(16);

        ck_true(q == 0, "malloc returns 0 without a heap");
    }
    arkrtos_cpp_free(0);   /* 空操作 */
    ck_u((unsigned long)arkrtos_cpp_heap_info(&total, &used, &maxf),
         (unsigned long)ARKRTOS_CPP_ERR_OFF, "heap_info reports OFF");
    ck_u(total, 0xFFFFu, "OFF leaves the outputs untouched");
    ck_u(arkrtos_cpp_heap_used(), 0u, "heap_used is 0 without a heap");
}

#endif /* ARKRTOS_CPP_HEAP_BYTES == 0 */

int main(void)
{
    arkrtos_cpp_host_panic_hook = on_panic;

#if (ARKRTOS_CPP_HEAP_BYTES > 0)
    case_heap_basic();
    case_heap_coalesce();
    case_heap_exhaust();
    case_heap_no_split_tail();
    case_free_foreign();
    case_operator_new();
#else
    case_heap_off();
#endif

#if (ARKRTOS_CPP_ATEXIT_MAX > 0)
    case_atexit();
#endif
    case_cxa_atexit();
    case_pure_virtual();
    case_guard();

    if(g_fails != 0)
    {
        printf("CPP HOST FAIL %d/%d checks\n", g_fails, g_checks);
        return 1;
    }
    printf("CPP HOST OK %d checks\n", g_checks);
    return 0;
}

#else /* ARKRTOS_USE_CPP == 0 */

int main(void)
{
    printf("CPP HOST SKIP (ARKRTOS_USE_CPP=0)\n");
    return 0;
}

#endif /* ARKRTOS_USE_CPP */
