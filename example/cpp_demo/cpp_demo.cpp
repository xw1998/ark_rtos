/**
* @file cpp_demo.cpp
* @brief QEMU 上两个架构共用的 C++ 运行期演示（U-51 / U-52 的板上证据）
* @details 这个文件存在的唯一目的是：把「C++ 到底能不能在这个内核上跑」从
*          文档里的一句话，变成串口上的一串读数。它**只**在 ARKRTOS_USE_CPP=1
*          的构建里参与编译（见 example/qemu_loongarch64/Makefile 与
*          example/qemu_riscv32/Makefile 的 USE_CPP 门控），默认档完全不进构建。
*          两个架构共用同一份源码：板级差异只在 arkrtos_board.h 的 puts/putu
*          两个出口上，读数模板逐字节相同，因此两边的串口输出可以直接 diff。
*
*          验证的五件事，每件都有对应的读数：
*
*          1. **全局构造器在 main 之前跑过**：g_global_probe 是非平凡构造的
*             全局对象，它的构造器由 start.S 遍历 .init_array 调起来；
*             这里读 s_ctor_runs / tag，非 1 就说明启动代码没接好。
*          2. **虚调用可用**：通过 Shape* 调到 Rect::area()，要的是一条不同
*             于静态绑定的读数（42）。基类有纯虚函数，所以 vtable 里必须
*             有 __cxa_pure_virtual 的地址 —— 链接过了就证明符号齐。
*          3. **函数内静态对象可用**：guarded_counter() 里是一个非平凡构造
*             的 static，走 __cxa_guard_acquire/release（本档**不**加
*             -fno-threadsafe-statics，故意让它走保护路径）。
*          4. **new / new[] / delete / delete[] 可用**：分配、查看 arena 用量
*             回落到分配前的值，一次拿两条读数。
*          5. **atexit 表可用**：全局对象的析构在构造时就登记进表（__cxa_atexit），
*             arkrtos_cpp_run_atexit() 逆序跑掉之后表要清空。
*
* @note 这里**不**测失败路径（new 失败直接停机、纯虚调用直接停机）——那些
*       会停机的路径在宿主用例 kernelsrc/tests/test_cpp_host.c 里跑，那边
*       有 EXPECT_PANIC 可以把停机接成一条断言。
* @author xw
*/

#include "arkrtos_types.h"
#include "arkrtos_cpp.h"

/* 板级头不在 kernelsrc/include 下（每个 port 自己一份），本仓库还没有给它
 * 加 extern "C" 包裹，所以在包含处补一层。这与「公共头无条件带包裹」不矛盾：
 * 那条规则管的是内核 API，板级头属于 port，按 port 的节奏走。 */
extern "C" {
#include "arkrtos_board.h"
#include "arkrtos_log.h"    /* 整行写口：一行 = 一次调用 */
}

/* ------------------------------------------------------------------------- */
/* 1. 全局对象：构造器在 main 之前（.init_array），析构器在 atexit 表里        */
/* ------------------------------------------------------------------------- */

static uint32 s_ctor_runs;
static uint32 s_dtor_runs;
/* Rect 的析构必须**有副作用**：只写 `~Rect() {}` 的话它是平凡的（trivial），
 * 新版 gcc（16.2 实测）对函数内静态对象就省掉 __cxa_atexit 登记了——而这台
 * 机上的旧工具链会登记，于是同一份源码在两代编译器上会读出 pending=1 与
 * pending=2 两种读数。模拟的不变式是「登记了就要跑掉」，不该随编译器优化
 * 漂移，所以这里让析构落一个计数，登记这件事就被语言语义钉死了。 */
static uint32 s_rect_dtors;

class GlobalProbe {
public:
    GlobalProbe() : tag_(0x55AA0001u) { s_ctor_runs = s_ctor_runs + 1u; }
    ~GlobalProbe() { s_dtor_runs = s_dtor_runs + 1u; }
    uint32 tag() const { return tag_; }

private:
    uint32 tag_;
};

static GlobalProbe g_global_probe;

/* ------------------------------------------------------------------------- */
/* 2. 虚函数：一个纯虚基类 + 一个实现类                                        */
/* ------------------------------------------------------------------------- */

class Shape {
public:
    virtual ~Shape() { }
    virtual uint32 area() const = 0;
    virtual uint32 kind() const { return 0u; }
};

class Rect : public Shape {
public:
    Rect(uint32 w, uint32 h) : w_(w), h_(h) { }
    ~Rect() override { s_rect_dtors = s_rect_dtors + 1u; }
    uint32 area() const override { return w_ * h_; }
    uint32 kind() const override { return 7u; }

private:
    uint32 w_;
    uint32 h_;
};

/* ------------------------------------------------------------------------- */
/* 3. 函数内静态对象：走 __cxa_guard_acquire / release                        */
/* ------------------------------------------------------------------------- */

static uint32 s_guarded_calls;

static uint32 guarded_area()
{
    /* 非平凡构造 → 编译器生成 guard 变量与 __cxa_guard_* 调用。 */
    static Rect s_unit(1u, 1u);

    s_guarded_calls = s_guarded_calls + 1u;
    return s_unit.area();
}

/* ------------------------------------------------------------------------- */
/* 演示主体                                                                    */
/* ------------------------------------------------------------------------- */

extern "C" int32 arkrtos_cpp_demo_run(void)
{
    uint32 total = 0u;
    uint32 used_before = 0u;
    uint32 max_before = 0u;
    uint32 used_after = 0u;
    uint32 max_after = 0u;
    uint32 used_freed = 0u;
    uint32 max_freed = 0u;
    int32  rc;
    uint32 ok;
    int32  ran;

    /* --- 1. 全局构造器 ------------------------------------------------- */
    ARKRTOS_CONSOLE_PRINTF("[cpp] ctor-runs=%lu tag=0x%08lx\n", (unsigned long)(s_ctor_runs), (unsigned long)(g_global_probe.tag()));

    /* --- 2. 虚调用 ----------------------------------------------------- */
    {
        Rect r(6u, 7u);
        Shape *ps = &r;

        ARKRTOS_CONSOLE_PRINTF("[cpp] vcall area=%lu kind=%lu\n", (unsigned long)(ps->area()), (unsigned long)(ps->kind()));
    }

    /* --- 3. 函数内静态对象 --------------------------------------------- */
    {
        uint32 a = guarded_area();
        uint32 b = guarded_area();

        ARKRTOS_CONSOLE_PRINTF("[cpp] guarded area=%lu calls=%lu\n", (unsigned long)(a + b), (unsigned long)(s_guarded_calls));
    }

    /* --- 4. new / delete ----------------------------------------------- */
    rc = arkrtos_cpp_heap_info(&total, &used_before, &max_before);
    ARKRTOS_CONSOLE_PRINTF("[cpp] heap rc=%lu total=%lu used=%lu maxfree=%lu\n", (unsigned long)((rc == ARKRTOS_CPP_OK) ? 1u : 0u), (unsigned long)(total), (unsigned long)(used_before), (unsigned long)(max_before));

    {
        Rect *p = new Rect(6u, 7u);

        ok = (p != 0) ? 1u : 0u;
        (void)arkrtos_cpp_heap_info(&total, &used_after, &max_after);
        ARKRTOS_CONSOLE_PRINTF("[cpp] new ok=%lu area=%lu used=%lu\n", (unsigned long)(ok), (unsigned long)((p != 0) ? p->area() : 0u), (unsigned long)(used_after));

        delete p;
        (void)arkrtos_cpp_heap_info(&total, &used_freed, &max_freed);
        ARKRTOS_CONSOLE_PRINTF("[cpp] delete used=%lu maxfree=%lu\n", (unsigned long)(used_freed), (unsigned long)(max_freed));
    }

    /* --- 4b. new[] / delete[] ------------------------------------------ */
    {
        uint32 *arr = new uint32[4];

        if(arr != 0)
        {
            uint32 i;
            uint32 sum = 0u;

            for(i = 0u; i < 4u; i = i + 1u)
            {
                arr[i] = 10u + i;
            }
            for(i = 0u; i < 4u; i = i + 1u)
            {
                sum = sum + arr[i];
            }

            ARKRTOS_CONSOLE_PRINTF("[cpp] newarr sum=%lu\n", (unsigned long)(sum));
        }
        else
        {
            ARKRTOS_CONSOLE_PRINTF("[cpp] newarr ok=0\n");
        }

        delete[] arr;
    }

    /* --- 5. atexit 表 -------------------------------------------------- */
    ARKRTOS_CONSOLE_PRINTF("[cpp] atexit pending=%lu\n", (unsigned long)(arkrtos_cpp_atexit_pending()));

    /* run_atexit 的返回值是**实际跑掉的条数**，不是 OK/ERR —— 登记过两条
     * 就得看到 2，看到 0 说明表是空的（或者登记根本没发生）。 */
    ran = arkrtos_cpp_run_atexit();
    ARKRTOS_CONSOLE_PRINTF("[cpp] atexit ran=%lu pending=%lu dtor-runs=%lu\n", (unsigned long)((ran > 0) ? (uint32)ran : 0u), (unsigned long)(arkrtos_cpp_atexit_pending()), (unsigned long)(s_dtor_runs));

    ARKRTOS_CONSOLE_PRINTF("[cpp] done\n");
    return ARKRTOS_CPP_OK;
}
