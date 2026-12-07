/**
* @file arkrtos_smp_sched.h
* @brief 调度分核（AMP）：次核自己的运行队列 + 显式任务迁移（默认关）
* @details 先把边界说清楚，免得被读成"支持对称多核"：
*
*          **全局调度器没有改**。arkrtos_current_task_id、就绪位图、延时链
*          仍然是 CPU0 那一份，单核行为逐字节不变。本模块只做一件事：
*          在次核上跑一个**独立的小运行队列**，任务可以由调用方显式迁移
*          过去、再显式要回来。内核不做负载均衡，也不会自动迁移。
*
*          与 ARKRTOS_USE_SMP 的分层：
*            - USE_SMP（地基）：每核状态块、次核启动、核间中断；
*            - USE_SMP_SCHED（本模块）：次核真的跑任务。
*          打开后者必须同时打开前者，且 ARKRTOS_CPU_NUM >= 2（两条都由
*          arkrtos_config.h 的 #error 拦下）。
*
*          **次核任务的四条限制**（不是建议，是这套实现的边界；违反第 1
*          条时 port 层按致命异常停机，不静默跑错）：
*            1) 不得发 SVC、不得调用任何内核 API（设备表/文件系统/同步对象
*               都没有跨核保护，次核进 SVC 等于制造静默数据竞争）；
*            2) 不支持延时与阻塞：迁移只接受 READY 任务，次核没有延时链，
*               也没有 WAIT 唤醒路径；
*            3) 次核节拍只累加本核计数，不推进全局 arkrtos_kernel_tick，
*               因此全局时间/软定时器仍由 CPU0 单一驱动；
*            4) 迁移是"请求 + 轮询"而不是即时握手：迁出到次核在次核的下一个
*               节拍生效，迁回 CPU0 也由 CPU0 每拍 poll 收走。上限都是 1 拍。
*
*          **CPU0 侧的一致性**：迁到次核的任务 status 仍是 READY（status 的
*          语义是"可运行"，不是"在 CPU0 的队列里"），所以 CPU0 的就绪集
*          重建 / 一致性自检 / 线性优选都必须跳过它们——判据是本模块的
*          arkrtos_smp_sched_owned_by_other()。这是本模块唯一的"侵入点"。
*
* @note 开关默认 0：关档下本文件不声明任何符号，arkrtos_smp_sched.c 是空
*       翻译单元，镜像体积与行为逐位不变。
*/

#ifndef __ARKRTOS_SMP_SCHED_H__
#define __ARKRTOS_SMP_SCHED_H__

#ifdef __cplusplus
extern "C" {
#endif
#include "arkrtos_types.h"
#include "arkrtos_config.h"

#if (ARKRTOS_USE_SMP_SCHED == 1)

/** @brief "本核空闲"的哨兵值（队列里/当前任务号都用它表示没有任务） */
#define ARKRTOS_SMP_SCHED_NIL           (-1)

/**
* @brief 次核进入调度域（不返回）
* @param cpu 硬件核号（必须 1..ARKRTOS_CPU_NUM-1）
* @details 由 arkrtos_smp_secondary_main() 调用：本核节拍定时器起来后，
*          在 WFI 循环里等第一拍——第一拍把空闲帧存进本核的 idle 槽，
*          之后的每一拍都从这里换到（或被换回）任务帧。
* @note 第一次节拍之前本核不跑任何任务。本核栈由汇编入口
*       (arkrtos_smp_secondary_entry) 设好，这里不再动 sp。
*/
void arkrtos_smp_sched_enter(uint32 cpu);

/**
* @brief 把任务迁到指定次核
* @param task_id 任务号（1..task_count）
* @param cpu     目标核号（1..ARKRTOS_CPU_NUM-1；0 不走这里）
* @return 0=已入次核运行队列；-1=任务号/核号非法；-2=目标核是 0（应调
*         arkrtos_smp_sched_task_back）；-3=任务不是 READY（RUNNING/WAIT/
*         DELAY/INVALID 一律拒绝）；-4=任务已归别的核；-5=目标队列满；
*         -6=任务正在 CPU0 上跑（运行中的任务仍挂在就绪链上，迁它等于
*         让两核共用一份栈帧，必须先等它阻塞或让出）
* @note 只在本核（CPU0）调用：它会摘 CPU0 的就绪链，那是全局结构。
*/
int32 arkrtos_smp_sched_task_to(int32 task_id, uint32 cpu);

/**
* @brief 把迁出去的任务要回 CPU0
* @param task_id 任务号
* @return 0=请求已登记（下一拍生效）；-1=任务号非法；-4=该任务本来就在 CPU0
* @details 只是置请求位，不搬任何链表：次核在下一次节拍里把任务摘出来、
*          置回 CPU0 归属并登记归还；CPU0 每拍 arkrtos_smp_sched_poll()
*          把它重新挂回就绪链。请求登记后重复调用是幂等的。
*/
int32 arkrtos_smp_sched_task_back(int32 task_id);

/**
* @brief 次核节拍上下文里的调度决策
* @param cpu   本核号
* @param frame 本次异常压在被中断上下文栈上的帧指针
* @return 要 ertn 回去的帧指针（可能已换成另一个任务，或换回本核空闲帧）
* @note 只在次核的异常入口调用，且调用时中断已关（在异常里）。它自己
*       用本核自旋锁与 CPU0 的迁移/回收动作互斥。
*/
uint32 arkrtos_smp_sched_switch(uint32 cpu, uint32 frame);

/** @brief 次核记一拍（由次核的定时器中断调用） */
void arkrtos_smp_sched_tick(uint32 cpu);

/**
* @brief CPU0 每拍回收"要回来"的任务
* @note 由 arkrtos_kernel_tick_handler 的节拍体调用（仅在开关打开时编译）。
*       没有待回收任务时是一次常数级判断。
*/
void arkrtos_smp_sched_poll(void);

/**
* @brief 当前在指定核上运行的任务下标
* @return -1=该核空闲（或核号非法）
*/
int32 arkrtos_smp_sched_cur(uint32 cpu);

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/**
* @brief 对称档读数：次核上"用户任务真的跑起来"的证据（给 QEMU 夹具用）
* @param cpu 次核号（1..CPU_NUM-1；0 号核没有这条读数）
* @param out 至少 4 个字的数组：[0] 切入 PLV3 任务的次数（>=1 即证据）、
*            [1] 本核换帧次数、[2] 本核当前任务下标（0xFFFFFFFF=空闲）、
*            [3] 本核节拍计数
* @return 0=成功；-1=out 为空 / 核号非法
* @note 只在 `ARKRTOS_USE_SMP_SYMMETRIC=1` 时存在；关档不声明符号。
*/
int32 arkrtos_smp_sched_sym_stat(uint32 cpu, uint32 *out);

/**
* @brief 故障摘任务后、次核现场「续上」新任务（对称档专用）
* @param cpu   本核号（必须是次核）
* @param frame 已由 arkrtos_cpu_fault_kill() 换成的新任务帧
* @return 要 ertn 恢复的帧
* @details 与 arkrtos_smp_sched_switch() 的区别只有「换人」这一步：故障路径里
*          arkrtos_sched_activate() 已经换过了，这里只补本核记账与出口计划
*          （装窗口 / 补 PRMD 在次核汇编出口的 arkrtos_smp_sched_prepare 落地）。
* @note 只能在**次核异常里、且已经换帧之后**调用；调用时本核仍持有 trap
*       入口那一层内核锁（出口还会 bkl_leave 一次）。
*/
uint32 arkrtos_smp_sched_resume(uint32 cpu, uint32 frame);
#endif

/**
* @brief 该任务是否归别的核
* @param task_idx 任务下标（0 起）
* @return 1=归次核（CPU0 的就绪集/自检必须跳过它），0=归 CPU0
* @note 开关关着时不存在这个符号；CPU0 侧的调用点都在同一开关内。
*/
uint8 arkrtos_smp_sched_owned_by_other(int32 task_idx);

/**
* @brief 读数快照（给自测/串口打印用）
* @param out 至少 8 个字的数组，依次写：
*            [0] 次核当前任务下标（-1=idle 转成 0xFFFFFFFF 报）
*            [1] 次核运行队列长度
*            [2] 次核切换次数
*            [3] 迁入次数
*            [4] 迁出次数
*            [5] 次核节拍计数
*            [6] 待回收队列非空标志
*            [7] 次核归属任务数（全表统计）
* @return 0=成功；-1=out 为空或没有次核
*/
int32 arkrtos_smp_sched_selftest(uint32 *out);

/**
* @brief 次核恢复现场前的最后一步：装窗口 + 补帧特权级（R3）
* @param frame 即将被 ertn 恢复的帧
* @details **只能由 arkrtos_context.S 的次核异常入口调用**，且必须在切到
*          本核静态栈之后（此刻 sp 还指向被打断任务的栈，可能就在旧窗口里，
*          就地写栈会改到别人的帧）。其余核/其余上下文调用等于自己把窗口
*          换掉，调用方的栈可能当场失效。
*/
void arkrtos_smp_sched_prepare(void *frame);

/**
* @brief 本核静态 trap 栈的地址区间（含头不含尾）
* @details 次核异常入口与调度器用它判断「这个帧指针是不是落在 trap 栈上」。
*          落在上面只说明一件事：这次异常打断的是上一次异常的处理程序
*          （嵌套异常）。此时帧不能当成任务上下文保存/恢复，栈也要接着被
*          打断的那一段往下用 —— 详见 arkrtos_context.S 次核入口的注释。
*/
uint32 arkrtos_smp_trap_stack_base(void);
uint32 arkrtos_smp_trap_stack_end(void);

/**
* @brief 次核窗口读数（R3）
* @param out 至少 3 个字的数组：[0] 次核装窗口成功的次数；
*            [1] 最近一次 install 的返回码（0=成功，负值=该档不支持/失败）；
*            [2] 次核当前装着的空间号（0xFFFFFFFF=没装过）
* @return 0=成功；-1=out 为空 / 没有次核 / 本档没有次核窗口这条路
*/
int32 arkrtos_smp_sched_win_stat(uint32 *out);

/**
* @brief 某核当前装着的窗口空间号（R4：失效回执要判断「该不该撤」）
* @param cpu 硬件核号
* @return 空间号；0xFFFFFFFF = 不知道 / 该核没装过 / 本档没有每核窗口
* @note 「不知道」不许当成 0：空间 0 是真实空间，混起来会让目标核去撤一个
*       它根本没有的条目，然后回一个看起来成功的回执。
*/
uint32 arkrtos_smp_sched_win_space(uint32 cpu);


#if (ARKRTOS_USE_SMP_BALANCE == 1)
/**
* @brief 自动均衡候选表的上限
* @note 候选表是"任务号"的固定小数组，不占 TCB、不改任务结构。上限是
*       有意压低的一个常数：这套策略只该服务少数几个纯计算任务，放进
*       几十个只会让"谁被迁走了"变得不可解释。
*/
#define ARKRTOS_SMP_BALANCE_MAX        4

/**
* @brief 把一个任务登记为可自动迁移的候选
* @param task_id 任务号（1..task_count）
* @return 0=已登记；-1=任务号非法；-2=候选表满；-3=已经在表里
* @details 调用方必须自己保证这个任务**不发 SVC、不调任何内核 API**：
*          次核没有跨核保护，自动迁移一个会发 SVC 的任务等于让它当场
*          致命停机。本模块无法从任务体看出这件事，所以登记是显式的。
*/
int32 arkrtos_smp_sched_auto_add(int32 task_id);

/**
* @brief 把一个任务从候选表里摘掉
* @return 0=已摘掉；-1=任务号非法；-4=本来就不在表里
* @note 只改候选表，不搬任何队列：已经迁到次核的任务仍然归次核，
*       要它回来请调 arkrtos_smp_sched_task_back()。
*/
int32 arkrtos_smp_sched_auto_del(int32 task_id);

/** @brief 当前候选任务数 */
uint32 arkrtos_smp_sched_auto_count(void);

/**
* @brief 读数快照（给自测/串口打印用）
* @param out 至少 4 个字的数组，依次写：自动迁出次数 / 自动要回次数 /
*            "次核空闲但没有可迁候选"的拍数 / 本策略跑了多少拍
* @return 0=成功；-1=out 为空
*/
int32 arkrtos_smp_sched_balance_stat(uint32 *out);
#endif /* ARKRTOS_USE_SMP_BALANCE == 1 */
#endif /* ARKRTOS_USE_SMP_SCHED == 1 */

#ifdef __cplusplus
}
#endif

#endif /* __ARKRTOS_SMP_SCHED_H__ */
