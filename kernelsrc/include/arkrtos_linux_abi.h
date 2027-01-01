/**
* @file arkrtos_linux_abi.h
* @brief Linux 系统调用 ABI 兼容层（带 MMU / MPU 目标上的 ELF 程序）
* @details 这里只回答一个问题：一个按 Linux 约定发起系统调用的**静态链接**
*          可执行文件，能不能在 Ark 的 ELF 用户任务里跑起来。答案是"能跑
*          一个最小集合"，不是"支持 Linux"：
*
*            - 支持（asm-generic 号）：openat 56 / close 57 / pipe2 59 /
*              read 63 / write 64 / pread64 67 / exit 93 / exit_group 94 /
*              set_tid_address 96 / clock_gettime 113 / uname 160 /
*              getpid 172 / getuid 174 / geteuid 175 / brk 214 / munmap 215 /
*              execve 221 / mmap 222 / mprotect 226；信号：kill 129 /
*              tkill 130 / tgkill 131 / rt_sigaction 134 /
*              rt_sigprocmask 135 / rt_sigreturn 139。
*            - 不支持：fork / clone、进程组、fd 继承（execve 保留 fd 但不复制
*              地址空间，没有父子）、socket、真 mmap 语义（页级映射、文件映射、
*              权限位）、跨任务信号投递（信号只投给当前任务）、futex。未知号
*              一律返回 -ENOSYS 并计数，绝不静默当成功。
*            - execve 只做「同任务换镜像」：装载失败（格式/架构/布局/签名）
*              旧镜像照常跑并返回负 errno；装载成功则不返回，帧换成新入口。
*            - mprotect 只做区间校验并返回 0，**不强制**：整窗是一块 PS=20 的
*              RWX 映射。它单独计数（arkrtos_linux_abi_stat(4)），读数时能
*              把"接受"与"强制"分开。
*
*          布局差异只在 port 层：LoongArch64 用 `syscall 0` + $a7，RISC-V 用
*          `ecall` + a7；Cortex-M 与 LA32 没有这条 ABI 的载体，端口层直接
*          回答"不是 Linux 调用"。
*
* @note 开关是 ARKRTOS_USE_LINUX_ABI（默认 0）。关档时本文件的宏退化为
*       常量 0，调用点不需要 #if，也不会引入任何符号或体积。
* @author xw
*/

#ifndef __ARKRTOS_LINUX_ABI_H__
#define __ARKRTOS_LINUX_ABI_H__

#ifdef __cplusplus
extern "C" {
#endif
#include "arkrtos_config.h"

#if (ARKRTOS_USE_LINUX_ABI == 1)

/**
* @brief 在 SVC 入口尝试按 Linux ABI 处理本次调用
* @param p_svc_ctx 系统调用上下文（SVC_Server 收到的那一个）
* @return 1 = 已处理（返回值已写回 a0）；0 = 不是 Linux 调用，交给 Ark 号表
* @details 必须在 Ark 自己的 switch 之前调用。判定完全由 port 层给出，
*          内核不感知寄存器布局；本函数也不会把 Ark 的 0x10..0x22 吃掉。
*/
int32 arkrtos_linux_abi_try(void *p_svc_ctx);

/**
* @brief 读计数器（内核 / shell 用）
* @param which 0 = 已处理，1 = 未知号（-ENOSYS），2 = 用户指针被拒，
*              3 = 其它失败，4 = mprotect 调用（关档接受但不强制、开档真改页）
* @return 计数值
*/
uint32 arkrtos_linux_abi_stat(uint32 which);

#if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
/* 按号直方图的读数口（只在 ARKRTOS_LINUX_ABI_SYSSTAT=1 时存在）。
 *
 * 它回答的是「这个二进制真正调了什么」，与「我们支持什么」是两个问题：
 * 真实发行版二进制卡住的地方，常常是一个我们没实现的号，要先把号拿到，
 * 才轮得上谈实现。
 *
 * 为什么整块放进 #if 而不是「关档时返回 0 的空壳」：空壳也是体积，
 * 默认档因此会多出上百字节目标码，与「默认关 = 零变化」的契约冲突。 */

/**
* @brief 已用槽数（前缀 [0, 返回值) 有效，按首次出现顺序）
*/
uint32 arkrtos_linux_abi_nr_slots(void);

/**
* @brief 读第 idx 个槽
* @param idx   槽下标
* @param p_nr  出参：系统调用号（可为 NULL）
* @return 该号的调用次数；越界返回 0
*/
uint32 arkrtos_linux_abi_nr_slot(uint32 idx, uint32 *p_nr);

/**
* @brief 槽用满之后未记名的调用次数（不静默丢）
*/
uint32 arkrtos_linux_abi_nr_overflow(void);
/* 失败回看环：最近几次「号已实现、处理函数返回负值」的调用。
 *
 * 直方图回答「这个二进制调了什么」，环回答「它为什么失败」。真实发行版
 * 二进制卡住时 glibc 只打印一句 errno 文案（"failed to map segment from
 * shared object"），没有返回值与实参就只能靠猜；环把号、返回值与 a0..a2
 * 留在内核里，`lxstat` 读出来就是能对得上的证据。 */

/**
* @brief 环里现有几条（<= 环长）
*/
uint32 arkrtos_linux_abi_fail_slots(void);

/**
* @brief 累计失败次数（单调，用来判断环有没有绕过圈）
*/
uint32 arkrtos_linux_abi_fail_count(void);

/**
* @brief 读环里第 idx 条（0 = 最老）
* @param idx   下标
* @param p_nr  出参：系统调用号（可为 NULL）
* @param p_ret 出参：返回值（负数，可为 NULL）
* @param p_arg 出参：a0..a2 三个实参（可为 NULL，指向 >=3 个 uint32）
* @return 1 = 有效；0 = 越界
*/
uint32 arkrtos_linux_abi_fail(uint32 idx, uint32 *p_nr, int32 *p_ret, uint32 *p_arg);

#if (ARKRTOS_USE_LINUX_SIGIO == 1)
/**
* @brief 读「进程组主人被拒」计数（T40，仅 SIGIO 档）
* @return 进程组目标因不存在被 -ESRCH 拒绝的累计次数（T88 起进程组本身被接受，
*          仅目标不存在才拒；保留该接口兼容旧读数）；reset 清零
*/
uint32 arkrtos_linux_abi_sigio_pgrp_refused(void);

/**
* @brief 读「SIGIO 真投递」计数（T40/T89，仅 SIGIO 档）
* @return 管道变可读时向主人（PID 或 PGRP 扇出命中成员）真投出去的 SIGIO 次数；reset 清零
*/
uint32 arkrtos_linux_abi_sigio_sent(void);
#endif
#endif /* ARKRTOS_LINUX_ABI_SYSSTAT */

#if (ARKRTOS_USE_LINUX_FORK == 1)
/* T90：作业控制只读观测钩子（测试用，先例同 T89 的 sigio 钩子）。
 * job_state 返回位图：bit0 stopped，bit1 reported，bit2 cont_pending，
 * bit8..15 stop_sig，bit16 entry_resume；非法任务号返回 0。
 * stop_ignored 返回「停信号被忽略」累计计数（端口不支持重放）；reset 清零。 */
uint32 arkrtos_linux_abi_job_state(int32 task_id);
uint32 arkrtos_linux_abi_stop_ignored(void);
#endif

/**
* @brief 清空每次 exec 都必须重置的状态（进程槽的 fd 表/信号状态、堆游标）
* @details 由 ELF 装载器在起跑前调用：exec 换的是当前任务的镜像，fd 表按
*          进程分槽（fork 关档只有槽 0，等价于旧版那张全局表），这里逐槽
*          清空，并把槽位与任务号的映射一起复位，下一个进 ABI 的任务重新
*          惰性分配。上一次留下的句柄与信号处理函数不该被下一次继承。
*/
void arkrtos_linux_abi_reset(void);

/**
* @brief 任务退出时由内核收尸路径调用（fork 记账收尾 + 唤醒等它的父进程）
* @param task_id 刚被置为 INVALID 的任务号
* @details 只有 ARKRTOS_USE_LINUX_FORK=1 时才有实体：
*            - 把「正在等这个子进程」的父进程从等待里唤醒（父进程 blocked
*              in wait4 时才会被唤醒，别的等待原因不动）；
*            - 按 Linux 的做法给父进程置一个 SIGCHLD 待投递位（默认动作是
*              忽略，与 Linux 一致，不会把没装处理函数的父进程弄死）；
*            - 放掉这个进程自己的 fd/信号状态槽（管道引用计数随之递减）。
*          调用点在 status 已置 INVALID、退出码已写好之后，被唤醒的父进程
*          读到的必然是终态。fork 关档时本函数编译成空宏，内核侧调用点也在
*          #if 里，默认档不产生任何符号与体积。
*/
void arkrtos_linux_abi_on_task_exit(int32 task_id);

/**
* @brief rseq_cs 的中止点：port 在**真正**切换任务之前调用（LA64 是 la_trap_c
*        的出口结算处，且只在被打断的是用户态时）
* @param p_frame 被打断上下文的 trap 帧（用户 PC 就在里面）
* @return 1 = 真把 PC 改到了 abort_ip；0 = 这一帧不需要动
* @details 只处理「该任务注册过 rseq、rseq_cs 非 0 且内容可信、PC 落在
*          [start_ip, start_ip + post_commit) 里」这一种现场；其余一律不动帧。
*          默认档（ARKRTOS_USE_LINUX_ABI=0）编译成 0，port 里的调用点也在
*          #if 里，默认镜像不产生符号、不产生费用。
*/
uint32 arkrtos_linux_abi_rseq_preempt(void *p_frame);

/**
* @brief 抢占式信号投递：port/调度器在「即将把控制权交回用户态、且打断的是
*        用户态」的切换点调用（LA64 是 la_trap_c 出口、对称调度是
*        sms_sym_switch），直接在被打断点的 trap 帧上铺信号帧
* @param p_frame 被打断上下文的 trap 帧
* @return 恒 0（调用方只关心帧有没有被改）
* @details 只投给当前占用本 ABI 进程状态的任务；不跑 job_stop（停止类默认
*          动作按忽略计数）；默认档（ARKRTOS_USE_LINUX_ABI=0）编译成 0。
*/
uint32 arkrtos_linux_abi_sig_preempt(void *p_frame);

/**
* @brief 把当前核号写回指定任务的 rseq.cpu_id / cpu_id_start（Linux 语义）
* @param task_id 即将在本核开始运行的任务号；<=0 或不合法时什么都不做
* @details 调用点在"本核开始跑某任务"处（对称调度 switch_in），那时页表窗口
*          已切到该任务。任务没注册 rseq 时是空操作。单核档核号恒 0，写回值
*          与注册时相同，行为不变。
*/
void arkrtos_linux_abi_rseq_cpu_update(int32 task_id);

#else

#define arkrtos_linux_abi_try(p_ctx)     (0)
#define arkrtos_linux_abi_stat(which)    (0u)
#define arkrtos_linux_abi_nr_slots()     (0u)
#define arkrtos_linux_abi_nr_slot(i, p)  (0u)
#define arkrtos_linux_abi_nr_overflow()  (0u)
#define arkrtos_linux_abi_fail_slots()   (0u)
#define arkrtos_linux_abi_fail_count()   (0u)
#define arkrtos_linux_abi_fail(i, n, r, a) (0u)
#define arkrtos_linux_abi_reset()        ((void)0)
#define arkrtos_linux_abi_on_task_exit(id) ((void)0)
#define arkrtos_linux_abi_rseq_preempt(f)  (0u)
#define arkrtos_linux_abi_sig_preempt(f)  (0u)
#define arkrtos_linux_abi_rseq_cpu_update(t) ((void)0)
#if (ARKRTOS_USE_LINUX_FORK == 1)
#define arkrtos_linux_abi_job_state(id)  (0u)
#define arkrtos_linux_abi_stop_ignored() (0u)
#endif

#endif /* ARKRTOS_USE_LINUX_ABI */

#ifdef __cplusplus
}
#endif

#endif /* __ARKRTOS_LINUX_ABI_H__ */
