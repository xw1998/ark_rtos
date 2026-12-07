/**
* @file arkrtos_smp_symmetric.h
* @brief 对称调度的准入锁：全局内核锁（BKL，默认关）
* @details 本模块只提供一样东西——**所有核的内核入口共用的一把锁**。它不
*          调度、不改任务表，也不假装自己让内核变成可伸缩 SMP。
*
*          ## 为什么是一把大锁，而不是逐对象的细粒度锁
*
*          内核里所有全局结构（任务表、就绪位图、延时链、同步对象、设备
*          表、文件表）都是单核时代的形状：临界区靠"关中断"就够了。要让
*          两个核同时进内核，有两条路——
*            1) 把每一处临界区改造成跨核自旋锁，逐对象论证、逐路径验证；
*            2) 在**内核入口**放一把锁，让"两个核同时在内核里"退化成
*               "任何时刻只有一个核在内核里"。
*          本档走第 2 条。它牺牲伸缩性，换来的是：内核里那几千行单核逻辑
*          一行都不用改，正确性可以直接从"同一时刻只有一个核在内核"推出来。
*          Linux 2.0 到 2.6 走的正是这条路；VxWorks 走的是第 1 条。
*
*          ## 三条纪律（违反就是死锁，不是性能问题）
*
*          1) **只在关中断的上下文里拿它**。本内核的全部内核入口都是
*             异常（SVC / 定时器 / IPI），硬件进异常时已清 CRMD.IE，所以
*             "关中断"天然成立；任务上下文里没有第二条进内核的路。
*          2) **持锁期间不得睡眠/阻塞**。要阻塞（delay、等信号量、等文件
*              IO）必须先 `arkrtos_smp_bkl_release_all()` 放锁，等重新被
*              ertn 恢复时再由端口层 `arkrtos_smp_bkl_restore()` 拿回来。
*              "恢复到同一深度"是必须的：被切下的现场是一个停在 ta_trap_c
*              中段的 C 栈，它返回后还会继续走 syscall 出口，那里默认
*             "我还有锁"。
*          3) **不得在持锁期间等另一颗核的回执**。唯一的例外是 TLB 失效
*             那条协议：它自己的回执槽与本锁无关，且目标核不需要拿锁就能
*             写回执（`arkrtos_smp_sd_target_poll` 在 IPI 处理里跑）。
*
*          ## 关档行为
*
*          `ARKRTOS_USE_SMP_SYMMETRIC=0`（默认）时本文件不声明任何符号，
*          `arkrtos_smp_symmetric.c` 是空翻译单元，镜像逐位不变。
*
* @author xw
*/

#ifndef __ARKRTOS_SMP_SYMMETRIC_H__
#define __ARKRTOS_SMP_SYMMETRIC_H__

#ifdef __cplusplus
extern "C" {
#endif
#include "arkrtos_types.h"
#include "arkrtos_config.h"

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)

/**
* @brief 拿内核锁（可重入：本核已持有时只加深嵌套）
* @return 拿锁之后的嵌套深度（>=1）
* @note 只在关中断的异常上下文调用。第一次拿锁会自旋等另一颗核出内核。
*       自旋是**无上限**的：另一颗核的内核临界区都是有限长的（没有睡眠、
*       没有 IO 等待），所以"自旋到死"只可能出现在纪律被违反时——那时
*       机器本来也已经错了，用超时兜住只会把死锁变成静默的数据竞争。
*/
uint32 arkrtos_smp_bkl_enter(void);

/**
* @brief 放内核锁（嵌套深度减一，减到 0 才真正释放）
* @note 未持有时调用是空操作（防御性，不破坏锁状态）。
*/
void arkrtos_smp_bkl_leave(void);

/**
* @brief 本核当前的嵌套深度
* @return 0=本核没持有
*/
uint32 arkrtos_smp_bkl_depth(void);

/**
* @brief 本核是否持有
* @return 1=持有，0=没持有
*/
uint32 arkrtos_smp_bkl_held(void);

/**
* @brief 彻底放锁，返回放之前的深度
* @return 放之前的嵌套深度（0 表示本来就没持有）
* @details 切任务前调用：把深度存进被换下任务的 TCB，等它被恢复时再用
*          arkrtos_smp_bkl_restore() 拿回同一深度。
*/
uint32 arkrtos_smp_bkl_release_all(void);

/**
* @brief 把锁拿回到指定深度
* @param depth arkrtos_smp_bkl_release_all() 的返回值
* @note 只用于恢复被换下任务的现场；depth 为 0 时是空操作。
*/
void arkrtos_smp_bkl_restore(uint32 depth);

/**
* @brief 读数快照（自测/串口打印用）
* @param out 至少 8 个字的数组，依次写：
*            [0] 最外层获取次数（重入不计）  [1] 重入获取次数
*            [2] 自旋轮询总数                [3] 单次自旋最大轮询数
*            [4] "进来时已被占"的次数        [5] 观察到的最大嵌套深度
*            [6] 当前持有者核号（0xFFFFFFFF=空闲）
*            [7] 当前持有者的嵌套深度
* @return 0=成功；-1=out 为空
*/
int32 arkrtos_smp_bkl_stat(uint32 *out);

/* ------------------------------------------------------------
 * 每核"正在跑谁"与换锁现场
 *
 * 这三件事必须放在本模块而不是 TCB 里：TCB 的字段一旦加进去，默认档的
 * 结构体尺寸就变了（镜像会跟着变）；而"哪个核正在跑哪个任务"本来就是
 * 对称档才存在的概念。
 * ------------------------------------------------------------ */

/**
* @brief 登记"任务 X 在这个核上跑"
* @param cpu 硬件核号
* @param task_id 任务号（0 = 空闲任务）
*/
void arkrtos_smp_sym_set_running(uint32 cpu, int32 task_id);

/**
* @brief 该核当前在跑的任务号
* @return 任务号；-2 = 该核没跑任何东西（尚未启动）
*/
int32 arkrtos_smp_sym_running(uint32 cpu);

/**
* @brief 该任务是否正在**别的**核上跑
* @param task_idx 任务下标（0 起）
* @return 1 = 正在别的核上跑（本核的就绪选择必须跳过它）
* @details 判据是"登记的运行核不是本核"，不是任务状态：一个 status=RUNNING
*          的任务在 CPU0 的模型里仍然挂在就绪桶里（时间片轮转靠这个），
*          所以只看 status 会把次核上正在跑的任务再挑一遍。
*/
int32 arkrtos_smp_sym_busy_elsewhere(int32 task_idx);

/**
* @brief 换下任务时：记下它被换下时的内核锁嵌套深度
* @param task_id 被换下的任务号（0 = 空闲任务）
* @param depth   arkrtos_smp_bkl_release_all() 的返回值
*/
void arkrtos_smp_sym_depth_store(int32 task_id, uint32 depth);

/**
* @brief 恢复任务时：把内核锁拿回到它被换下时的深度
* @param task_id 即将恢复的任务号（0 = 空闲任务）
* @note 新任务从没存过深度，按 0 处理（拿 0 次锁）。
*/
void arkrtos_smp_sym_depth_restore(int32 task_id);

/**
* @brief 换下任务时的两件事：放掉内核锁、把深度记到该任务名下
* @param old_id 被换下的任务号（0 = 空闲任务）
* @note 由调度切换路径在**真正 ertn 到新帧之前**调用。此后到新任务恢复
*       现场之间，本核不在内核里，另一颗核可以自由进内核。
*/
void arkrtos_smp_sym_switch_out(int32 old_id);

/**
* @brief 恢复任务时的两件事：登记"本核在跑它"、把锁拿回同一深度
* @param task_id 即将恢复的任务号（0 = 空闲任务）
* @note 由端口层的 trap 出口在拿到新帧之后调用——那时本核已经回到
*       "内核里"，与 entry 处的 arkrtos_smp_bkl_enter() 严格配对。
*/
void arkrtos_smp_sym_switch_in(int32 task_id);

/**
* @brief 恢复任务的「就地切换路径」版本：只把任务自己的深度拿回来
* @param task_id 即将恢复的任务号
* @note 与 arkrtos_smp_sym_switch_in() 的差别只有一处：**不加入口那一层**。
*       异常路径在入口已经 bkl_enter() 过、出口还会 bkl_leave()，而就地
*       切换路径 ertn 之后 C 栈就没了、没有人会再 leave，两层计数口径必须
*       分开，否则任务的锁深度会一次比一次深。
*/
void arkrtos_smp_sym_switch_in_task(int32 task_id);

/**
* @brief 读数快照（自测/串口打印用）
* @param out 至少 4 个字的数组，依次写：登记的运行核数 / 观察到
*            "别的核正在跑"的次数 / 因换任务而放锁的次数 / 恢复拿锁的次数
* @return 0=成功；-1=out 为空
*/
int32 arkrtos_smp_sym_stat(uint32 *out);

/* ------------------------------------------------------------
 * 调度启动门闩
 *
 * 次核的第一次定时器打断可能早于引导核的第一次 arkrtos_sched_activate()。
 * 那一刻 s_run_task[] 还是全 0（没有核登记在跑任何任务），次核的就绪选择
 * 会把引导核**正要开始跑**的同一个任务选出来，两核拿到同一份栈指针——
 * 现象是次核 ertn 到别人的栈上、在 eentry 里嵌套异常停机。
 *
 * 门闩把"次核参与调度"推迟到引导核真的把第一个任务推上 CPU 之后：
 * 引导核在第一次 arkrtos_sched_activate() 末尾置位，次核在此之前只空转。
 * 代价是启动初期几拍空闲，换来的是没有任何核在别人的栈上跑。
 * ------------------------------------------------------------ */

/**
* @brief 打开调度启动门闩（只由引导核在首次激活任务后调用）
* @note 幂等；重复调用不改变语义。
*/
void arkrtos_smp_sym_go(void);

/**
* @brief 门闩是否已打开
* @return 1=已打开（次核可以参与调度）；0=未打开
*/
int32 arkrtos_smp_sym_is_go(void);

/* ------------------------------------------------------------
 * CPU 亲和性（对称档）
 *
 * 为什么不放进 TCB：TCB 是布局敏感结构，加一个字段会让默认关闭档的
 * 结构体尺寸一起变，与"关档逐位不变"的承诺冲突。掩码放本模块自己的
 * 数组里，初值「全部核允许」，未登记过的任务天然可跑在任何核上。
 * ------------------------------------------------------------ */

/**
* @brief 设置任务的 CPU 亲和性掩码
* @param task_idx 任务下标（0 起）
* @param mask     允许运行的核掩码（bit i = 核 i）；空掩码或含
*                 >= ARKRTOS_CPU_NUM 的位一律 -1
* @return 0=成功；-1=下标/掩码非法
* @details 只改掩码位，不跨核换帧：若该任务此刻正跑在一个不被允许的核上，
*          给那个核置一次「亲和性自迁移」标记，由它的下一次节拍把它送回
*          全局就绪集，再由允许的核接手。自迁移因此是"延后一拍生效"的，
*          与 AMP 档"请求 + 轮询"同一取向。
*/
int32 arkrtos_smp_sym_set_affinity(int32 task_idx, uint32 mask);

/**
* @brief 读任务的 CPU 亲和性掩码
* @return 掩码；下标非法时返回 0
*/
uint32 arkrtos_smp_sym_get_affinity(int32 task_idx);

/**
* @brief 把某个任务槽位的亲和性复位成「全部核」
* @details 槽位复用不许继承上一个任务的亲和性。任务表是静态表，`INVALID`
*          的槽位会被下一个任务原样拿走；若不在注册时复位，一个被钉在某颗
*          核上的老任务退出后，新任务会莫名其妙只能在那颗核上跑。这不是
*          理论风险：`linux_rseq` 的 tick 抢占夹具（两线程都钉 CPU0）就曾
*          因此间歇性跑不起来——槽位复用带来的旧掩码把兄弟线程钉在了次核，
*          主线程在本核上一个人忙等，节拍永远切不到别人。
*          真正的「从父任务继承」由装载器在注册之后调
*          `arkrtos_smp_sym_affinity_inherit()` 补上（与 Linux 的 fork 一致：
*          只继承父的，不继承"上一个占这个坑的"）。
* @param task_idx 0 起算的任务下标
*/
void arkrtos_smp_sym_affinity_reset(int32 task_idx);

/**
* @brief 子任务继承父任务的 CPU 亲和性（fork/clone/exec 的既有语义）
* @details Linux 的 fork/clone 让子任务继承父任务的 CPU 掩码；execve 也保留。
*          注册时掩码已被复位成「全部核」，这里再覆盖成父的那一份。
*          必须在「新任务对另一颗核可见」之后仍成立：调用点在装载器关中断
*          并持内核锁的段内，另一颗核进不了内核，看不到中间态。
* @param child_idx  子任务下标（0 起算）
* @param parent_idx 父任务下标（0 起算）；非法时子任务保持「全部核」
* @return 0=已写入；-1=下标非法（不改任何状态）
*/
int32 arkrtos_smp_sym_affinity_inherit(int32 child_idx, int32 parent_idx);

/**
* @brief 该任务是否只能留在 CPU0（特权/内核态任务）
* @details 对称档的适用面是「非特权任务可以上多核」：非特权任务进内核只能
*          走异常入口，内核入口持 BKL；而特权任务直接调内核 API，BKL 盖不到
*          它们。返回 1 表示该任务被硬边界钉在 CPU0。
* @return 1=只能跑 CPU0；0=可以跑任一核（下标非法按 1 处理，宁严不宽）
*/
int32 arkrtos_smp_sym_priv_pinned(int32 task_idx);

/**
* @brief 该任务是否被允许跑在指定核上
* @return 1=允许；0=不允许（下标/核号非法、或特权任务被问到非 0 号核，都算 0）
*/
int32 arkrtos_smp_sym_cpu_allowed(int32 task_idx, uint32 cpu);

/**
* @brief 取走本核的「亲和性自迁移」标记（读后清零）
* @return 1=本核当前任务必须离开（亲和性已不允许它留在这里）；0=不需要
*/
int32 arkrtos_smp_sym_take_migrate(uint32 cpu);

#endif /* ARKRTOS_USE_SMP_SYMMETRIC == 1 */

/* ============================================================
 * 跨核内核锁（默认档展开成空气）
 *
 * @details `arkrtos_smp_bkl_enter/leave` 只在对称档存在，可**任务上下文**
 *          （不是异常上下文）里也有一些「改全局结构」的短段需要挡住宿主核：
 *          典型的是 ELF 装载的 `elf_start_task()`——它注册任务那一刻任务
 *          就进了全局就绪集，而 `ARKRTOS_ENTER_CRITICAL()` 只关本核中断。
 *
 *          纪律：`..._KERNEL_LOCK()` **必须在关中断之后**调用。任务上下文
 *          本来没关中断，所以调用方要先 `ARKRTOS_ENTER_CRITICAL()`（顺带
 *          解决「拿锁后本核 tick 又进来重入」的问题），再 LOCK。
 *
 *          关档时两个宏都是 `(void)0`，`elf_start_task()` 的既有行为逐条
 *          保留（单核本来就没有第二个核能看见半配置状态）。
 * ============================================================ */
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
#define ARKRTOS_SMP_KERNEL_LOCK()      (void)arkrtos_smp_bkl_enter()
#define ARKRTOS_SMP_KERNEL_UNLOCK()    arkrtos_smp_bkl_leave()
#else
#define ARKRTOS_SMP_KERNEL_LOCK()      ((void)0)
#define ARKRTOS_SMP_KERNEL_UNLOCK()    ((void)0)
#endif

#ifdef __cplusplus
}
#endif
#endif /* __ARKRTOS_SMP_SYMMETRIC_H__ */
