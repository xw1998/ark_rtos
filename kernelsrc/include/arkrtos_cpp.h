/**
* @file arkrtos_cpp.h
* @brief C++ 运行期支撑：让「用 C++ 写应用」在 -fno-exceptions -fno-rtti
*        的前提下真的能跑起来。
* @details 「C++ 不能用」在很长一段时间里由两件互不相干的事组成，这里把边界
*          说清楚，免得下次又有人以为开了这个开关就什么都有了：
*
*          1. **头文件**：公共头必须带 `extern "C"` 包裹，否则同一个函数在
*             两个 TU 里一个 C++ linkage、一个 C linkage，链接期报
*             `conflicting declaration with 'C' linkage`（实测就是这样发现
*             `arkrtos_event_set_from_isr` 与聚合头 `arkrtos.h` 的重复声明）。
*             这一半**没有开关**：__cplusplus 在 C 编译器里根本不存在，
*             包裹对 C 构建逐字节无影响，所以所有公共头无条件带。
*
*          2. **运行期符号**（本模块）：编译器会生成对 C++ 标准库的调用，
*             嵌入式目标上没有 libstdc++，于是链接失败。这里补齐
*             `-fno-exceptions -fno-rtti` 那一套最小集合：
*
*               - `__cxa_pure_virtual`：纯虚函数被调用 = 代码走到了它本来
*                 不该到的状态。记 ARKRTOS_FAULT_CPPFAIL 并停机（关中断），
*                 不「返回后继续执行」—— 那是让一个已经证伪的状态继续跑。
*               - `__cxa_atexit` / `__cxa_finalize` / `__dso_handle`：
*                 带析构函数的静态对象在构造时登记，退出时（`atexit` 语义）
*                 逆序跑。目标机通常不退出，所以表只是「登记过什么」的证据
*                 与 `arkrtos_cpp_run_atexit()` 的入口。
*               - `__cxa_guard_acquire` / `__cxa_guard_release` /
*                 `__cxa_guard_abort`：函数内静态对象的初始化保护。内核是
*                 单核 + 关中断实现的（见实现里的注释），不是原子 CAS；
*                 多核上函数内静态对象的并发首次构造不在本模块的保证里。
*               - `operator new` / `new[]` / `delete` / `delete[]`（含 C++14
*                 的 sized delete）：静态 arena，首次适配 + 相邻空闲块合并。
*                 分配失败**不返回空**（-fno-exceptions 下返回空等于让调用者
*                 拿空指针去解引用），而是记 CPPFAIL 并停机；要「失败可判」
*                 的代码请自己调 arkrtos_cpp_malloc() 看返回值。
*
*          3. **全局构造器**：不在本模块。构造器由启动代码跑：
*             LoongArch64 的 start.S 已按 .init_array 遍历（老式 .ctors 用
*             -1 作结束标记也收）；ARM Compiler 的 `__main` 在 C 库初始化里
*             做同一件事；RISC-V 的 qemu 示例按 docs/C++支持.md 的片段接。
*             也就是说：**没有 arkrtos_cpp_init()**，因为「谁来遍历构造器」
*             是链接脚本与启动文件的问题，放进库里只能多一条会忘的调用。
*
* @note 默认关（ARKRTOS_USE_CPP = 0）。关档整文件编成空 TU：nm 查不到任何
*       已定义全局符号，链接与行为逐字节不变。
*/

#ifndef ARKRTOS_CPP_H
#define ARKRTOS_CPP_H

#include "arkrtos_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 返回码：值不得单独修改（多个名字共用 -1 是有意的，分名只为表意）。 */
#define ARKRTOS_CPP_OK          (0)    /**< 成功 */
#define ARKRTOS_CPP_ERR_PARAM   (-1)   /**< 参数非法（空指针 / 长度 0） */
#define ARKRTOS_CPP_ERR_OFF     (-2)   /**< 开关关着或该档未提供（如堆大小为 0） */
#define ARKRTOS_CPP_ERR_NOMEM   (-3)   /**< 堆里放不下这块 */
#define ARKRTOS_CPP_ERR_FULL    (-4)   /**< atexit 表已满 */

/* ------------------------------------------------------------------
 * 静态对象的析构登记（__cxa_atexit 的 C 入口）
 * ------------------------------------------------------------------ */

/**
* @brief 登记一个退出时要跑的析构函数。
* @param fn  函数指针（不得为空）
* @param arg 传给 fn 的参数（通常是对象地址）
* @return OK / ERR_PARAM / ERR_OFF / ERR_FULL
* @details `__cxa_atexit` 走的就是这里。登记顺序即构造顺序，
*          arkrtos_cpp_run_atexit() 逆序执行（C++ 语义）。
* @note 这个表不清空、不覆盖：满了就是 ERR_FULL，不会悄悄丢掉一条析构。
*/
int32  arkrtos_cpp_atexit(void (*fn)(void *), void *arg);

/**
* @brief 逆序跑完所有已登记的析构（每次登记只跑一次）。幂等。
* @return 实际执行的条数（关档返回 ERR_OFF）
* @note 目标机通常不退出，这是给「受控关机 / 换镜像前」留的入口；
*       析构函数里再登记新条目是允许的，会在同一轮里继续跑。
*/
int32  arkrtos_cpp_run_atexit(void);

/**
* @brief 还挂着的析构条数。
*/
uint32 arkrtos_cpp_atexit_pending(void);

/* ------------------------------------------------------------------
 * C++ 堆（operator new 的 C 入口）
 * ------------------------------------------------------------------ */

/**
* @brief 从 C++ 静态 arena 里分配一块。
* @param bytes 字节数（0 视为 1，POSIX new 语义）
* @return 8 字节对齐的指针；失败返回 0（**不**停机 —— 这是可判路径）
* @note 与 operator new 的区别是失败行为：new 失败停机，这里返回 0。
*       两者的存储是同一块 arena，free 可以混用。
*/
void  *arkrtos_cpp_malloc(uint32 bytes);

/**
* @brief 归还 arkrtos_cpp_malloc / operator new 拿到的块。
* @details 相邻空闲块在归还时就地合并；指针为空是合法的空操作。
*          传入不是本 arena 的指针是**未定义行为**，本模块不扫描指针范围
*          来「猜错」——那会把一个编程错误变成慢速的内存踩踏。
*/
void   arkrtos_cpp_free(void *ptr);

/**
* @brief 堆读数（任一输出可为空）。
* @param total    [out] arena 总字节
* @param used     [out] 已分配（含块头）字节
* @param max_free [out] 当前最大空闲块（字节）——「最大的还能放多大」，
*                 不是空闲总和
* @return OK / ERR_OFF（堆大小为 0）
* @note 这是给诊断与自检用的读数，不是分配保证：读完之后别的任务仍可能
*       把它分配掉。
*/
int32  arkrtos_cpp_heap_info(uint32 *total, uint32 *used, uint32 *max_free);

/**
* @brief 已分配字节数（含块头）。关档或堆为 0 返回 0。
*/
uint32 arkrtos_cpp_heap_used(void);

#ifdef __cplusplus
}
#endif

#endif /* ARKRTOS_CPP_H */
