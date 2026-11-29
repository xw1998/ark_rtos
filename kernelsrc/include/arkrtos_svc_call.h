/**
* @file arkrtos_svc_call.h
* @brief Toolchain-independent SVC entry helpers for the App / Driver SDK.
* @details The unprivileged side (App, Driver) never touches kernel internals:
*          every system service is reached with an SVC instruction carrying the
*          service number as its 8-bit immediate. How that instruction is
*          emitted differs per compiler, which is what this header hides:
*
*            - ARM Compiler 5 (armcc): the __svc(n) intrinsic.
*            - ARM Compiler 6 (armclang) and other compilers: the SVC
*              instruction is emitted directly through inline assembly, with
*              the arguments pinned to r0/r1/r2.
*
*          Both encodings are identical on the wire: the kernel decodes the
*          service number from the SVC immediate in the stacked return address,
*          so the two paths are interchangeable.
*
*          The inline-assembly path follows the AAPCS argument order, which is
*          the same order the kernel expects to find in the exception frame.
*
* @note  Keep this header dependency-free: it is included by both SDKs and by
*        kernel-side code, so it must not pull in board or partition settings.
* @author xw
*/

#ifndef __ARKRTOS_SVC_CALL_H__
#define __ARKRTOS_SVC_CALL_H__

#ifdef __cplusplus
extern "C" {
#endif
#if defined(__CC_ARM)

/* ---------------------------------------------------------------------------
 * ARM Compiler 5 (armcc). The intrinsic emits SVC #num and passes arguments
 * and the return value the ordinary AAPCS way, so a declaration is enough.
 * ------------------------------------------------------------------------- */

/** Declare an SVC service that takes one argument and returns a value. */
#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)          ret __svc(num) name(t0);
/** Declare an SVC service that takes two arguments and returns a value. */
#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)      ret __svc(num) name(t0, t1);
/** Declare an SVC service that takes three arguments and returns a value. */
#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)  ret __svc(num) name(t0, t1, t2);
/** Declare an SVC service that takes one argument and returns nothing. */
#define ARKRTOS_SVC_DECL_V1(num, name, t0)              void __svc(num) name(t0);
/** Declare an SVC service that takes two arguments and returns nothing. */
#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)          void __svc(num) name(t0, t1);

#elif defined(__riscv)

/* ---------------------------------------------------------------------------
 * RISC-V（GCC / Clang，RV32/RV64）。`ecall` 没有立即数字段
 * （ARKRTOS_ARCH_SVC_NUM_BITS = -1），所以系统调用号经 a7 传递 —— 与
 * Linux 的 RISC-V ABI 同一约定；参数仍在 a0~a2，返回值在 a0。
 * 内核侧 arkrtos_port_syscall_num() 从 trap 帧的 a7 槽读出号码。
 *
 * 注意：这里用显式寄存器变量把操作数钉在 a0/a1/a2/a7 上，编译器负责在
 * 进出内联汇编时搬运，因此不需要在 asm 里手写栈帧。
 * ------------------------------------------------------------------------- */

#define ARKRTOS_STR_(x)  #x
#define ARKRTOS_STR(x)   ARKRTOS_STR_(x)

/* Inline attribute for the ecall wrappers. The ARM branch below defines the
 * same macro inside its own exclusive branch, so the two never collide. */
#ifndef ARKRTOS_INLINE
#define ARKRTOS_INLINE  static inline __attribute__((unused))
#endif

/** Declare an SVC service that takes one argument and returns a value. */
#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)                            \
    ARKRTOS_INLINE ret name(t0 a0)                                        \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        register unsigned long r_a7 __asm("a7") = (unsigned long)(num);    \
        __asm volatile ("ecall" : "+r"(r_a0) : "r"(r_a7) : "memory");      \
        return (ret)r_a0;                                                 \
    }

/** Declare an SVC service that takes two arguments and returns a value. */
#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)                        \
    ARKRTOS_INLINE ret name(t0 a0, t1 a1)                                 \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \
        register unsigned long r_a7 __asm("a7") = (unsigned long)(num);    \
        __asm volatile ("ecall" : "+r"(r_a0) : "r"(r_a1), "r"(r_a7) : "memory"); \
        return (ret)r_a0;                                                 \
    }

/** Declare an SVC service that takes three arguments and returns a value. */
#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)                    \
    ARKRTOS_INLINE ret name(t0 a0, t1 a1, t2 a2)                          \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \
        register unsigned long r_a2 __asm("a2") = (unsigned long)(a2);     \
        register unsigned long r_a7 __asm("a7") = (unsigned long)(num);    \
        __asm volatile ("ecall" : "+r"(r_a0) : "r"(r_a1), "r"(r_a2), "r"(r_a7) : "memory"); \
        return (ret)r_a0;                                                 \
    }

/** Declare an SVC service that takes one argument and returns nothing. */
#define ARKRTOS_SVC_DECL_V1(num, name, t0)                                \
    ARKRTOS_INLINE void name(t0 a0)                                       \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        register unsigned long r_a7 __asm("a7") = (unsigned long)(num);    \
        __asm volatile ("ecall" : "+r"(r_a0) : "r"(r_a7) : "memory");      \
    }

/** Declare an SVC service that takes two arguments and returns nothing. */
#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)                            \
    ARKRTOS_INLINE void name(t0 a0, t1 a1)                                \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \
        register unsigned long r_a7 __asm("a7") = (unsigned long)(num);    \
        __asm volatile ("ecall" : "+r"(r_a0) : "r"(r_a1), "r"(r_a7) : "memory"); \
    }

#elif defined(__loongarch__)

/* ---------------------------------------------------------------------------
 * LoongArch（GCC）。`syscall code` 的 code 是 15 位立即数，直接写在指令里
 * （ARKRTOS_ARCH_SVC_NUM_BITS = 15），所以不需要像 RISC-V 那样借 a7 传号。
 * 参数按 LoongArch psABI 走 a0~a2，返回值在 a0；内核侧
 * arkrtos_port_syscall_num() 从 ERA 处的指令字解出 code。
 *
 * 注意：这里用显式寄存器变量把操作数钉在 a0/a1/a2 上，编译器负责在进出
 * 内联汇编时搬运，因此不需要在 asm 里手写栈帧。
 * ------------------------------------------------------------------------- */

#define ARKRTOS_STR_(x)  #x
#define ARKRTOS_STR(x)   ARKRTOS_STR_(x)

/* Same reason as the RISC-V branch: declared-but-uncalled services must not
 * trip -Wall. */
#ifndef ARKRTOS_INLINE
#define ARKRTOS_INLINE  static inline __attribute__((unused))
#endif

/** Declare an SVC service that takes one argument and returns a value. */
#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)                            \
    ARKRTOS_INLINE ret name(t0 a0)                                        \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        __asm volatile ("syscall " ARKRTOS_STR(num) : "+r"(r_a0) : : "memory"); \
        return (ret)r_a0;                                                 \
    }

/** Declare an SVC service that takes two arguments and returns a value. */
#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)                        \
    ARKRTOS_INLINE ret name(t0 a0, t1 a1)                                 \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \
        __asm volatile ("syscall " ARKRTOS_STR(num)                        \
                        : "+r"(r_a0) : "r"(r_a1) : "memory");              \
        return (ret)r_a0;                                                 \
    }

/** Declare an SVC service that takes three arguments and returns a value. */
#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)                    \
    ARKRTOS_INLINE ret name(t0 a0, t1 a1, t2 a2)                          \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \
        register unsigned long r_a2 __asm("a2") = (unsigned long)(a2);     \
        __asm volatile ("syscall " ARKRTOS_STR(num)                        \
                        : "+r"(r_a0) : "r"(r_a1), "r"(r_a2) : "memory");   \
        return (ret)r_a0;                                                 \
    }

/** Declare an SVC service that takes one argument and returns nothing. */
#define ARKRTOS_SVC_DECL_V1(num, name, t0)                                \
    ARKRTOS_INLINE void name(t0 a0)                                       \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        __asm volatile ("syscall " ARKRTOS_STR(num) : "+r"(r_a0) : : "memory"); \
    }

/** Declare an SVC service that takes two arguments and returns nothing. */
#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)                            \
    ARKRTOS_INLINE void name(t0 a0, t1 a1)                                \
    {                                                                     \
        register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \
        register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \
        __asm volatile ("syscall " ARKRTOS_STR(num)                        \
                        : "+r"(r_a0) : "r"(r_a1) : "memory");              \
    }

#else

/* ---------------------------------------------------------------------------
 * ARM Compiler 6 (armclang), GCC and Clang. There is no __svc intrinsic, so
 * the wrapper emits the SVC instruction itself. The arguments are pinned to
 * r0/r1/r2 by means of explicit register variables - the very registers the
 * kernel reads out of the exception stack frame - and the result comes back
 * in r0.
 *
 * The service number goes through two levels of stringification so that a
 * macro such as ARKRTOS_SVC_DRV_MGR is expanded before it becomes text.
 * ------------------------------------------------------------------------- */

#define ARKRTOS_STR_(x)  #x
#define ARKRTOS_STR(x)   ARKRTOS_STR_(x)

/* Some services are declared by a given SDK but only called from the other one;
 * marking the wrappers unused keeps -Wall quiet without changing the code. */
#define ARKRTOS_INLINE  static inline __attribute__((unused))

/* ---------------------------------------------------------------------------
 * A-profile 上 SVC 会吃掉被打断上下文的 LR
 *
 * ARMv7-A 的异常入口无条件把 LR_<当前模式> 写成「返回地址」。User 模式下 LR
 * 是独立的 bank，所以不影响被中断的用户代码；但本内核现阶段把**任务跑在
 * SVC 模式**（User 模式需要每任务 SVC 栈 + 用户 sp 槽，见
 * kernelsrc/port/arm/cortex-a7/arkrtos_context.S 文件头的边界说明），任务与
 * 内核共用同一个 LR_svc —— 一条 SVC 就把调用者压在 LR 里的返回地址抹掉了，
 * 内核返回后 `bx lr` 会跳回 SVC 之后那条指令自身，形成活锁。
 *
 * 因此在 A-profile 上由包装函数自己把 LR 存到栈上（push/pop 各一条指令），
 * 让异常帧里的 LR 槽无论被写成什么都无所谓 —— 复制的 LR 在 rfeia 回到
 * `pop {lr}` 时立刻被还原。M-profile 不需要：硬件异常帧里压的是**异常
 * 发生前**的 LR，所以按 __ARM_ARCH_PROFILE 分档，M 侧生成的代码与原来相同。
 * ------------------------------------------------------------------------- */
#if defined(__ARM_ARCH_PROFILE) && (__ARM_ARCH_PROFILE == 'A')
#define ARKRTOS_SVC_ASM_BEGIN   "sub sp, sp, #8\n\tstr lr, [sp]\n\t"
#define ARKRTOS_SVC_ASM_END     "\n\tldr lr, [sp]\n\tadd sp, sp, #8"
#else
#define ARKRTOS_SVC_ASM_BEGIN   ""
#define ARKRTOS_SVC_ASM_END     ""
#endif

/** Declare an SVC service that takes one argument and returns a value. */
#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)                          \
    ARKRTOS_INLINE ret name(t0 a0)                                     \
    {                                                                 \
        register unsigned int r0 __asm("r0") = (unsigned int)a0;      \
        __asm volatile (ARKRTOS_SVC_ASM_BEGIN "svc #" ARKRTOS_STR(num) \
                        ARKRTOS_SVC_ASM_END : "+r"(r0) : : "memory"); \
        return (ret)r0;                                               \
    }

/** Declare an SVC service that takes two arguments and returns a value. */
#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)                      \
    ARKRTOS_INLINE ret name(t0 a0, t1 a1)                              \
    {                                                                 \
        register unsigned int r0 __asm("r0") = (unsigned int)a0;      \
        register unsigned int r1 __asm("r1") = (unsigned int)a1;      \
        __asm volatile (ARKRTOS_SVC_ASM_BEGIN "svc #" ARKRTOS_STR(num) \
                        ARKRTOS_SVC_ASM_END                             \
                        : "+r"(r0) : "r"(r1) : "memory");             \
        return (ret)r0;                                               \
    }

/** Declare an SVC service that takes three arguments and returns a value. */
#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)                  \
    ARKRTOS_INLINE ret name(t0 a0, t1 a1, t2 a2)                       \
    {                                                                 \
        register unsigned int r0 __asm("r0") = (unsigned int)a0;      \
        register unsigned int r1 __asm("r1") = (unsigned int)a1;      \
        register unsigned int r2 __asm("r2") = (unsigned int)a2;      \
        __asm volatile (ARKRTOS_SVC_ASM_BEGIN "svc #" ARKRTOS_STR(num) \
                        ARKRTOS_SVC_ASM_END                             \
                        : "+r"(r0) : "r"(r1), "r"(r2) : "memory");    \
        return (ret)r0;                                               \
    }

/** Declare an SVC service that takes one argument and returns nothing. */
#define ARKRTOS_SVC_DECL_V1(num, name, t0)                              \
    ARKRTOS_INLINE void name(t0 a0)                                    \
    {                                                                 \
        register unsigned int r0 __asm("r0") = (unsigned int)a0;      \
        __asm volatile (ARKRTOS_SVC_ASM_BEGIN "svc #" ARKRTOS_STR(num) \
                        ARKRTOS_SVC_ASM_END : "+r"(r0) : : "memory"); \
    }

/** Declare an SVC service that takes two arguments and returns nothing. */
#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)                          \
    ARKRTOS_INLINE void name(t0 a0, t1 a1)                             \
    {                                                                 \
        register unsigned int r0 __asm("r0") = (unsigned int)a0;      \
        register unsigned int r1 __asm("r1") = (unsigned int)a1;      \
        __asm volatile (ARKRTOS_SVC_ASM_BEGIN "svc #" ARKRTOS_STR(num) \
                        ARKRTOS_SVC_ASM_END                             \
                        : "+r"(r0) : "r"(r1) : "memory");             \
    }

#endif /* __CC_ARM */

#ifdef __cplusplus
}
#endif

#endif /* __ARKRTOS_SVC_CALL_H__ */
