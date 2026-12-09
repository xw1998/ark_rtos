/**
* @brief Ark RTOS App SDK - 入口与退出胶水
* @details 入口是**用户自己写的标准 C `main()`**：
*
*              #include <stdio.h>
*
*              int main(void)
*              {
*                  printf("Hello, World!\n");
*                  return 0;
*              }
*
*          启动桩（`arkrtos_app_start.s` / `arkrtos_app_start_gcc.s`）完成
*          `.data` 初值拷贝与 `.bss` 清零后直接调用 `main()`。SDK **不再
*          提供 `main()`**，也不再要求用户写 `AppMain()`——用户源码里就是
*          一段能在 Linux / Windows 上直接编译的普通 C 程序。
*
*          返回语义：C 标准里 `main` 返回等于进程结束；这里没有进程，只有
*          任务，所以 `return` 或 `exit()` 都会结束当前 App 任务（SVC
*          0x1B/3），由内核回收该任务的栈。App 若另有线程，它们继续运行。
*          `ARKRTOS_USE_EXIT_CODE=1` 的构建里，C 库启动代码用 `main` 的返回
*          值调 `exit()`，于是它一路变成任务退出码（SVC 0x1B/4），shell 的
*          `exec` / `wait` 能读到——在这之前 `arkrtos_app_exit()` 把码丢掉了，
*          `return 3` 与 `return 0` 在板上长得一模一样。
*
*          Keil(microlib/AC6) 的退出链是 `exit -> _sys_exit`，GCC(newlib)
*          是 `exit -> _exit`。这里两个都给出**强定义**，避免落到库的默认桩
*          （默认桩是 `BKPT` 或死循环，程序会莫名其妙停在 HardFault）。
*          同一个工程里不要再把 `arkrtos_libc_glue.c` 也编进来：那份文件
*          提供了另一套 `_sys_exit`，二者只能选一（普通 App 工程默认不含它；
*          POSIX_DEMO / FS_DEMO / SOCKET_DEMO 用的是 libc_glue 那一套）。
*/

#include "arkrtos.h"

/* 防御性兜底怎么写：这些位置紧接着一个"不会返回"的调用（任务退出 / 退出链），
 * 写 `for(;;)` 只是为了让编译器确信本函数没有可达的末尾。但 `-fanalyzer`
 * 会把这种死循环报成 infinite loop [CWE-835]——那是真的死循环的告警，不该
 * 被我们的兜底写法消费掉。所以这里用 `__builtin_unreachable()`：它表达的是
 * "上一步不会返回"，正是本意，静态分析也不会再报。
 * AC5（__CC_ARM）没有这个内置函数，退回死循环：AC5 侧没有静态分析门禁，
 * 而且这条路径永远走不到。 */
#if defined(__GNUC__) || defined(__clang__) || \
    (defined(__ARMCC_VERSION) && (__ARMCC_VERSION >= 6010050))
#define ARK_APP_NORETURN_TAIL() __builtin_unreachable()
#else
#define ARK_APP_NORETURN_TAIL() do { for(;;) { } } while(0)
#endif

/**
* @brief 标准 C 的退出路径：结束当前线程（带退出码）
* @param code 退出码；ARKRTOS_USE_EXIT_CODE=1 时交给内核（SVC 0x1B/4），
*             之后 shell 的 exec / wait 能读到；关档时忽略，行为与之前的
*             普通退出逐位相同
* @note 不会返回。App 的其它线程不受影响。
*/
void arkrtos_app_exit(int code)
{
#if (ARKRTOS_USE_EXIT_CODE == 1)
    /* 码先交给内核再 kill：内核把码落进 TCB，装载器在任务变 INVALID 的那
     * 一次观察里取走。这里不做任何判定，也不等谁来收。 */
    arkrtos_thread_exit_code(code);
#else
    (void)code;

    arkrtos_thread_exit();
#endif

    /* arkrtos_thread_exit() 不再返回；这一句只是防御性兜底，保证就算退出
     * 路径出了意外也不会跑到别的代码上。 */
    ARK_APP_NORETURN_TAIL();
}

#if defined(__CC_ARM) || defined(__ARMCC_VERSION) || defined(__GNUC__)
/* 两条退出链都接上：AC5/AC6 走 `_sys_exit`，GCC/newlib 走 `_exit`。 */
void _sys_exit(int code)
{
    arkrtos_app_exit(code);

    /* arkrtos_app_exit() 不会返回；这一句只是让编译器确信本函数没有可达的末尾
     * （GCC 把 `_exit` 声明为 noreturn，走到末尾会报
     * "'noreturn' function does return"）。 */
    ARK_APP_NORETURN_TAIL();
}

void _exit(int code)
{
    arkrtos_app_exit(code);

    /* arkrtos_app_exit() 不会返回；这一句只是让编译器确信本函数没有可达的末尾
     * （GCC 把 `_exit` 声明为 noreturn，走到末尾会报
     * "'noreturn' function does return"）。 */
    ARK_APP_NORETURN_TAIL();
}
#endif
