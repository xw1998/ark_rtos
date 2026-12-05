/**
* @file arkrtos.h
* @brief Ark RTOS 应用 API 头文件（用户态唯一需要包含的头文件）
* @details 应用程序（用户态）包含本文件即可使用全部操作系统接口。
*          所有调用最终通过 SVC 指令陷入内核态执行，对用户透明，
*          用法与普通函数一致。
* @note 本文件只含声明；实现分别位于 kernelsrc/app/oslib.c（内核工程内应用）
*       与 kernelsrc/sdk/app_sdk/arkrtos_oslib.c（独立应用固件）。
* @author xw
* @date 2026.05.03
*/

#ifndef __ARKRTOS_H__
#define __ARKRTOS_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "arkrtos_types.h"
#include "arkrtos_features.h"   /* 特性开关：下面带门控的声明据此裁剪 */
#include "arkrtos_ulog.h"
#include "arkrtos_version.h"

/** @defgroup sync_ret 同步原语返回码
 *  @{
 *  与内核 arkrtos_def.h 保持同一组数值。内核头文件对应用不可见，
 *  而这些数值是接口契约的一部分（调用方要据此判断“本次没拿到资源”），
 *  所以在这里再给一份，避免文档里提到的名字在应用侧拿不到。
 *  内核编译单元会同时包含两个头文件，#ifndef 保证不会重定义。
 */
#ifndef ARKRTOS_SYNC_OK
#define ARKRTOS_SYNC_OK             (0)
#endif
#ifndef ARKRTOS_SYNC_ERR_PARAM
#define ARKRTOS_SYNC_ERR_PARAM      (-1)
#endif
#ifndef ARKRTOS_SYNC_ERR_TIMEOUT
#define ARKRTOS_SYNC_ERR_TIMEOUT    (-2)
#endif
#ifndef ARKRTOS_SYNC_ERR_DELETED
#define ARKRTOS_SYNC_ERR_DELETED    (-3)
#ifndef ARKRTOS_SYNC_ERR_WOULDBLOCK
#define ARKRTOS_SYNC_ERR_WOULDBLOCK (-4)
#endif
#endif
/** @} */

/** @defgroup task 任务管理
 *  @{ */

/**
* @brief 当前任务睡眠指定毫秒（阻塞调度）
* @param ms 睡眠时间，单位毫秒
* @note 睡眠期间任务状态为等待，CPU 交给其他就绪任务。
*/
void   arkrtos_task_wait(uint32 ms);

/**
* @brief 等待当前任务的周期结束（周期任务同步用）
* @note 任务须在配置表中设置了周期；未到期即阻塞，到期自动唤醒。
*/
void   arkrtos_task_wait_period(void);

/**
* @brief 微秒级忙等延时（不引起任务切换）
* @param us 延时时间，单位微秒
* @note 占用 CPU，只适合极短延时（如外设时序），长延时应使用 arkrtos_task_wait。
*/
void   arkrtos_task_delay(uint32 us);

/**
* @brief 终止当前任务
* @note 仅能终止自身；任务槽位转为 INVALID，可经 arkrtos_task_recover_req 恢复。
*/
void   arkrtos_task_kill(void);
/** @} */

/** @defgroup sysinfo 系统信息
 *  @{ */

/**
* @brief 获取系统运行时间
* @return 自内核启动以来的毫秒数
*/
uint32 arkrtos_get_time_ms(void);

/**
* @brief 获取 CPU 空闲率
* @return 空闲率（百分比 0~100）
* @note 需开启 ARKRTOS_USE_CPU_LOAD 配置。
*/
uint32 arkrtos_get_cpu_usage(void);
/** @} */

/** @defgroup event 事件
 *  @{ */

/**
* @brief 创建命名事件
* @param name 事件名（字符串）
* @return 事件句柄，失败返回负值
*/
int32  arkrtos_event_create(const char *name);

/**
* @brief 等待事件触发
* @param handle  事件句柄
* @param timeout 超时时间（ms），0 表示不等待，负值表示永久等待
*/
int32  arkrtos_event_wait(int32 handle, int32 timeout);

/**
* @brief 触发事件，唤醒所有等待该事件的任务
* @param handle 事件句柄
*/
void   arkrtos_event_set(int32 handle);
/** @} */

/* 32 位事件集（ARKRTOS_USE_ESET=1 才有；与上面的"事件"是两套不同语义，
 * 见 docs/同步原语与令牌守恒.md 的分工表）：
 *   事件   = 单标志 + 广播 + 自动复位，set 唤醒所有等待者；
 *   事件集 = 32 个独立位 + 按掩码等待（OR / AND）+ 可选命中后清除。 */
#if (ARKRTOS_USE_ESET == 1)
/** @defgroup eset 32 位事件集
 *  @{
 */

/* 等待选项：OR 与 AND 必须二选一，CLEAR 可叠加。数值是接口契约的一部分。 */
#define ARKRTOS_ESET_OPT_OR         (0x01u)   /* 掩码内任一位成立即返回 */
#define ARKRTOS_ESET_OPT_AND        (0x02u)   /* 掩码内所有位都成立才返回 */
#define ARKRTOS_ESET_OPT_CLEAR      (0x04u)   /* 命中后清除命中的位 */

/**
* @brief 创建命名事件集（32 位）
* @param name 事件集名（字符串）
* @return 事件集句柄，失败返回负值
*/
int32  arkrtos_eset_create(const char *name);

/**
* @brief 等待事件集里的一组位
* @param handle  事件集句柄
* @param mask    要等的位（非 0）
* @param opt     ARKRTOS_ESET_OPT_OR / _AND 二选一，可 | ARKRTOS_ESET_OPT_CLEAR
* @param p_got   成功时写入本次拿到的位（调用方缓冲）
* @param timeout 超时（ms）：0 = 只试一次，负值 = 永久等待
* @return 0 = 拿到位（见 *p_got）；ARKRTOS_SYNC_ERR_TIMEOUT = 超时；
*         ARKRTOS_SYNC_ERR_DELETED = 等待期间对象被删除；负值 = 参数/句柄错误
* @note AND 命中时 *p_got 等于 mask；OR 命中时只含当时成立的那些位。
*       带 CLEAR 时，交给调用方的位同时从对象里清掉，且只交给一个等待者。
*/
int32  arkrtos_eset_wait(int32 handle, uint32 mask, uint32 opt,
                         uint32 *p_got, int32 timeout);

/**
* @brief 置位（可累加）：flags |= mask
* @param handle 事件集句柄
* @param mask   要置的位（非 0）
* @return 0 成功，负值失败
* @note 没有等待者时位留在对象里，下一次 wait 直接命中，不会丢事件。
*/
int32  arkrtos_eset_set(int32 handle, uint32 mask);

/**
* @brief 中断中置位（语义与 arkrtos_eset_set 相同）
* @param handle 事件集句柄
* @param mask   要置的位（非 0）
* @return 0 成功，负值失败
*/
int32  arkrtos_eset_set_from_isr(int32 handle, uint32 mask);

/**
* @brief 清除若干位：flags &= ~mask
* @param handle 事件集句柄
* @param mask   要清的位
* @return 0 成功，负值失败
*/
int32  arkrtos_eset_clear(int32 handle, uint32 mask);

/**
* @brief 查询当前置位情况
* @param handle  事件集句柄
* @param p_flags 输出：当前 32 位掩码
* @return 0 成功，负值失败
*/
int32  arkrtos_eset_get(int32 handle, uint32 *p_flags);

/**
* @brief 删除事件集（等待者以 ARKRTOS_SYNC_ERR_DELETED 放走）
* @param handle 事件集句柄
* @return 0 成功，负值失败
*/
int32  arkrtos_eset_delete(int32 handle);
/** @} */
#endif /* ARKRTOS_USE_ESET == 1 */

/** @defgroup sem 信号量
 *  @{ */

/**
* @brief 创建计数信号量
* @param name       信号量名
* @param init_count 初始计数值
* @return 信号量句柄，失败返回负值
*/
int32  arkrtos_sem_create(const char *name, int32 init_count);

/**
* @brief 等待信号量（计数减一，计数为 0 时阻塞）
* @param handle  信号量句柄
* @param timeout 超时时间（ms），0 表示不等待，负值表示永久等待
* @return 0=成功；ARKRTOS_SYNC_ERR_TIMEOUT(-2)=等待超时（未获得资源）；其它负值=参数错误
*/
int32  arkrtos_sem_wait(int32 handle, int32 timeout);

/**
* @brief 释放信号量（唤醒等待者或计数加一）
* @param handle 信号量句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_sem_post(int32 handle);

/**
* @brief 删除信号量
* @param handle 信号量句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_sem_delete(int32 handle);
/** @} */

/** @defgroup mutex 互斥锁
 *  @{ */

/**
* @brief 创建互斥锁（带优先级继承，防止优先级反转）
* @param name 互斥锁名
* @return 互斥锁句柄，失败返回负值
*/
int32  arkrtos_mutex_create(const char *name);

#if (ARKRTOS_USE_MTX_RECURSIVE == 1)
/**
* @brief 创建递归互斥锁（同一任务可重复加锁，解锁需与加锁次数配平）
* @param name 互斥锁名
* @return 互斥锁句柄，失败返回负值
* @note 普通 arkrtos_mutex_create 创建的锁仍不可递归，重复加锁返回 -1。
*/
int32  arkrtos_mutex_create_recursive(const char *name);
#endif
#if (ARKRTOS_USE_WAITMULTI == 1)
/** @defgroup waitmulti 多对象同时等待
 *  @{ */
/**
* @brief 探测一组句柄里哪些已就绪（不消费令牌）
* @param handles     句柄数组（信号量 / 互斥锁 / 消息队列 / 事件混用均可）
* @param n           句柄个数，1..ARKRTOS_WAITMULTI_MAX_OBJS
* @param opt         ARKRTOS_WM_OPT_ANY（任意一个就绪）或 ARKRTOS_WM_OPT_ALL
* @param timeout_ms  超时：0=只探一次；>0=最多等这么多毫秒；<0=一直等
* @param ready_mask 输出：bit i 对应 handles[i]，1=就绪（暂不满足时也可读）
* @return 0=满足条件；-1=参数/句柄非法；-2=超时仍未满足
* @note 非破坏性：就绪的对象不会被取走，调用方随后要用各自的 timeout=0
*       接口去取。带超时的等待是轮询实现，唤醒延迟上限是一个轮询周期；
*       32 位事件集需要每条目带掩码，本接口不支持。
*/
int32  arkrtos_wait_multi(const uint32 *handles, uint32 n, uint32 opt,
                          int32 timeout_ms, uint32 *ready_mask);
/** @} */
#endif

/**
* @brief 加锁
* @param handle  互斥锁句柄
* @param timeout 超时时间（ms），0 表示不等待，负值表示永久等待
* @return 0=成功；ARKRTOS_SYNC_ERR_TIMEOUT(-2)=等待超时（未获得资源）；其它负值=参数错误
*/
int32  arkrtos_mutex_lock(int32 handle, int32 timeout);

/**
* @brief 解锁（仅持有者可解锁）
* @param handle 互斥锁句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_mutex_unlock(int32 handle);

/**
* @brief 删除互斥锁
* @param handle 互斥锁句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_mutex_delete(int32 handle);
/** @} */

/** @defgroup cond 条件变量
 *  @{ */

/**
* @brief 创建条件变量
* @param name 条件变量名（最长 7 个字符）
* @return 条件变量句柄，失败返回负值
*/
int32  arkrtos_cond_create(const char *name);

/**
* @brief 等待条件（原子地释放互斥锁并挂起，醒来后重新持有互斥锁）
* @param cond_handle  条件变量句柄
* @param mutex_handle 当前任务已持有的互斥锁句柄
* @param timeout      超时时间（ms），负值表示永久等待；0 不支持
*                     （条件变量必须“释放互斥量后等待”，给 0 只会得到一个参数错误）
* @return 0=被 signal/broadcast 唤醒；ARKRTOS_SYNC_ERR_TIMEOUT(-2)=超时；
*         ARKRTOS_SYNC_ERR_DELETED(-3)=等待期间对象被删除；其它负值=参数错误
* @note 无论返回什么，返回时都已重新持有 mutex_handle（POSIX 契约）。
* @note 调用前必须先持有 mutex_handle，否则返回参数错误；
*       释放锁与入等待队列在内核内部一次做完，不会丢失 signal。
*/
int32  arkrtos_cond_wait(int32 cond_handle, int32 mutex_handle, int32 timeout);

/**
* @brief 唤醒一个等待者（没有等待者时不算错误）
* @param handle 条件变量句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_cond_signal(int32 handle);

/**
* @brief 唤醒全部等待者
* @param handle 条件变量句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_cond_broadcast(int32 handle);

/**
* @brief 删除条件变量（唤醒全部等待者并告知对象已删除）
* @param handle 条件变量句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_cond_delete(int32 handle);
/** @} */

/** @defgroup dev 设备 IO
 *  @{ */

/**
* @brief 打开设备
* @param name  设备名（内置驱动或独立驱动注册的名字）
* @param param 设备相关参数（由驱动解释，无参数填 0）
* @return 设备句柄，失败返回负值
*/
int32  arkrtos_dev_open(const char *name, uint32 param);

/**
* @brief 关闭设备
* @param handle 设备句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_dev_close(int32 handle);

/**
* @brief 从设备读取数据
* @param handle 设备句柄
* @param pdata  接收缓冲区
* @param len    期望读取长度（字节）
* @return 实际读取长度，负值表示错误
*/
int32  arkrtos_dev_read(int32 handle, void *pdata, int32 len);

/**
* @brief 向设备写入数据
* @param handle 设备句柄
* @param pdata  发送缓冲区
* @param len    写入长度（字节）
* @return 实际写入长度，负值表示错误
*/
int32  arkrtos_dev_write(int32 handle, void *pdata, int32 len);

/**
* @brief 设备控制命令
* @param handle 设备句柄
* @param code   控制命令码（由驱动定义）
* @param value  命令参数
* @return 0 或正值=成功，负值=失败
*/
int32  arkrtos_dev_ctrl(int32 handle, uint32 code, uint32 value);

/**
* @brief 声明本任务对某设备的崩溃"遗言"（硬件安全态）
* @param dev_name 设备名（本任务必须先 open 过它，否则内核拒绝）
* @param cmd      传给设备驱动的控制命令码
* @param val      命令参数
* @return 0=成功；-1=本任务并未持有该设备；-2=参数非法
* @note 本任务死亡（自退/被杀/故障恢复）时，由内核（不是本 App）对该设备执行
*       drv_ctrl(cmd,val)，防止 App 崩溃后电机/机床/机械臂等硬件失控。
*       需内核 ARKRTOS_HW_SAFE=1，否则返回 -1。
*/
int32  arkrtos_dev_set_will(const char *dev_name, int32 cmd, int32 val);
/** @} */

/** @defgroup mq 消息队列
 *  @{ */

/**
* @brief 创建消息队列
* @param name 队列名
* @return 消息队列句柄，失败返回负值
* @note 队列深度与单条消息长度由 ARKRTOS_MQ_DEPTH / ARKRTOS_MQ_MSG_WORDS 配置。
*/
int32  arkrtos_mq_create(const char *name);

/**
* @brief 发送消息（消息按字拷贝入队）
* @param handle    消息队列句柄
* @param buf       消息缓冲区
* @param len_words 消息长度（以 32 位字为单位）
* @param timeout   队列满时的等待时间（ms），0 表示不等待，负值表示永久等待
* @return 0=成功，负值=失败
*/
int32  arkrtos_mq_send(int32 handle, void *buf, int32 len_words, int32 timeout);

/**
* @brief 接收消息（阻塞式）
* @param handle    消息队列句柄
* @param buf       接收缓冲区
* @param len_words 缓冲区可容纳的字数
* @param timeout   超时时间（ms），0 表示不等待，负值表示永久等待
* @return 实际收到的字数，负值=超时或错误
*/
int32  arkrtos_mq_recv(int32 handle, void *buf, int32 len_words, int32 timeout);

/**
* @brief 删除消息队列
* @param handle 消息队列句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_mq_delete(int32 handle);
/** @} */

#if (ARKRTOS_USE_SBUF == 1)
/** @defgroup sbuf 流缓冲 / 消息缓冲
 *  @{ */

/**
* @brief 创建流缓冲
* @param name 缓冲名（最长 7 字节）
* @return 句柄，失败返回负值
* @note 每个对象固定占用 ARKRTOS_SBUF_BUF_SIZE 字节静态缓冲，没有动态内存。
*       同一块缓冲既可以按字节流（arkrtos_sbuf_*）用，也可以按消息
*       （arkrtos_mbuf_*）用，但两者不要混用：消息靠长度头定界，
*       掺进裸字节流后长度头就错位了。
*/
int32  arkrtos_sbuf_create(const char *name);

/**
* @brief 写入字节流
* @param handle     流缓冲句柄
* @param buf        数据
* @param len        字节数（不得超过 ARKRTOS_SBUF_BUF_SIZE）
* @param timeout_ms 0=不等待，负值=永久等待
* @return 实际写入的字节数（>0，可能小于 len）；负值为错误码
* @note 与其他 RTOS 的流缓冲一致：空间不够时能写多少写多少，
*       返回实际量，调用方据此推进偏移后再写剩下的部分。
*/
int32  arkrtos_sbuf_send(int32 handle, const void *buf, int32 len, int32 timeout_ms);

/**
* @brief 读取字节流
* @return 实际读出的字节数（>0）；负值为超时/参数错误
*/
int32  arkrtos_sbuf_recv(int32 handle, void *buf, int32 len, int32 timeout_ms);

/**
* @brief 中断上下文写入（不阻塞：满了返回负值）
* @return 实际写入的字节数
*/
int32  arkrtos_sbuf_send_from_isr(int32 handle, const void *buf, int32 len);

/** @brief 当前已存字节数，负值=句柄非法 */
int32  arkrtos_sbuf_used(int32 handle);
/** @brief 当前剩余空间字节数，负值=句柄非法 */
int32  arkrtos_sbuf_free(int32 handle);
/** @brief 清空缓冲（唤醒等待空间的写者） */
int32  arkrtos_sbuf_reset(int32 handle);
/** @brief 删除缓冲（等待者收到"对象已删除"，不会睡到超时） */
int32  arkrtos_sbuf_delete(int32 handle);

/**
* @brief 发送一条带长度头的消息（整条原子）
* @return 0=整条写入；负值=超时/NOSPC(比整块缓冲还大)/参数错误
*/
int32  arkrtos_mbuf_send(int32 handle, const void *buf, int32 len, int32 timeout_ms);

/**
* @brief 接收一条消息
* @param buf 接收缓冲；比消息小时整条丢弃并返回 ARKRTOS_SBUF_ERR_TOO_SMALL
* @return 消息长度（>0）；负值为错误码
*/
int32  arkrtos_mbuf_recv(int32 handle, void *buf, int32 len, int32 timeout_ms);

/** @brief 中断上下文发送消息（整条写入，放不下返回负值） */
int32  arkrtos_mbuf_send_from_isr(int32 handle, const void *buf, int32 len);

/** @brief 下一条完整消息的长度；没有完整消息返回负值（可先问长度再准备缓冲） */
int32  arkrtos_mbuf_peek_len(int32 handle);
/** @} */
#endif /* ARKRTOS_USE_SBUF */

#if (ARKRTOS_USE_MEMPOOL == 1)
/** @defgroup mpool 固定块内存池
 *  @{ */

/* 与内核头文件 arkrtos_mempool.h 保持同一组定义：应用侧看不到内核头文件，
   池名长度与快照字段是接口契约，所以在应用侧再给一份。
   字段顺序即 SVC 回填顺序，改动必须两侧同时改。 */
#ifndef ARKRTOS_MPOOL_NAME_MAX
#define ARKRTOS_MPOOL_NAME_MAX   (8)
#endif

/** @brief 池的只读快照 */
typedef struct {
    char     name[ARKRTOS_MPOOL_NAME_MAX];
    uint32   block_size;      /* 每块字节数 */
    uint32   block_count;     /* 总块数 */
    uint32   free_count;      /* 当前空闲块数 */
    uint32   alloc_ok;        /* 累计分配成功次数 */
    uint32   alloc_fail;      /* 累计分配失败次数 */
    uint32   free_bad;        /* 累计非法释放（被拒绝）次数 */
    uint32   peak_used;       /* 历史最大同时占用块数 */
} arkrtos_mpool_stat_t;

/**
* @brief 在调用者提供的内存区上创建固定块池
* @param name        池名（非空，长度 < ARKRTOS_MPOOL_NAME_MAX）
* @param pool        内存区首地址，必须整段落在本任务的可见 RAM 内
* @param block_size  每块字节数，必须 >= 指针宽度且按指针宽度对齐
* @param block_count 块数，必须 > 0
* @return >=0 句柄；负值=参数非法/名字重复/对象表已满/内存区不在可见 RAM
* @note 池不加锁也不阻塞：分配与释放都在极短临界区内完成，可以被中断调用
*       的前提是同一池不在中断里与任务里同时释放同一个块（那本来就是错用）。
*       任务下线时，该任务创建的池会被内核自动回收（内存区归调用者，不会释放）。
*/
int32  arkrtos_mpool_create(const char *name, void *pool, uint32 block_size, uint32 block_count);

/**
* @brief 取一块（不阻塞）
* @return 块地址；0 表示当前没有空闲块或句柄非法
*/
void  *arkrtos_mpool_alloc(int32 handle);

/**
* @brief 归还一块
* @return 0=成功；负值=句柄非法或指针不属于本池（池状态保持不变）
*/
int32  arkrtos_mpool_free(int32 handle, void *p);

/** @brief 取池快照 @return 0=成功；负值=句柄非法或输出区不在可见 RAM */
int32  arkrtos_mpool_query(int32 handle, arkrtos_mpool_stat_t *out);

/** @brief 销毁池（只释放对象表项，调用者提供的内存区不受影响） */
int32  arkrtos_mpool_delete(int32 handle);
/** @} */
#endif /* ARKRTOS_USE_MEMPOOL */


/** @defgroup timer 软定时器
 *  @{ */

/**
* @brief 创建软定时器
* @param name 定时器名
* @return 定时器句柄，失败返回负值
*/
int32  arkrtos_timer_create(const char *name);

/**
* @brief 启动定时器
* @param handle   定时器句柄
* @param period_ms 定时周期（ms）
* @param mode     0=单次触发，1=周期触发（ARKRTOS_TIMER_MODE_x）
* @param cb       到期回调函数
* @param arg      回调参数
* @return 0=成功，负值=失败
* @note 回调在专用定时器任务上下文中执行，不在中断内运行，
*       因此回调中可以安全调用其它系统调用。
*/
int32  arkrtos_timer_start(int32 handle, uint32 period_ms, uint32 mode,
                         void (*cb)(void *), void *arg);

/**
* @brief 停止定时器
* @param handle 定时器句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_timer_stop(int32 handle);

/**
* @brief 删除定时器
* @param handle 定时器句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_timer_delete(int32 handle);
/** @} */

/** @defgroup diag 任务状态与故障诊断
 *  @{ */

/**
* @brief 查询任务状态
* @param task_id 任务号（从 1 开始）
* @return 任务状态枚举值（arkrtos_task_status_t），-1 表示任务号非法
*/
int32  arkrtos_task_status_get(int32 task_id);

/**
* @brief 请求恢复（重启）指定任务
* @param task_id 任务号（从 1 开始）
* @return 0=成功，-1=参数非法
* @note 重建任务栈帧并重新调度，用于任务级故障恢复。
*/
int32  arkrtos_task_recover_req(int32 task_id);

/**
* @brief 获取故障记录条数
* @return 当前环形缓冲区中已记录的故障条数
*/
int32  arkrtos_fault_record_count(void);

/**
* @brief 读取一条故障记录
* @param index 记录序号（从 0 开始）
* @param out3  用户缓冲区（3 个字）：[0]=故障类型，[1]=任务号，[2]=发生时刻 tick
* @return 0=成功，负值=失败
*/
int32  arkrtos_fault_record_read(int32 index, uint32 *out3);
/** @} */

/** @defgroup isr 中断安全 API（仅限中断服务程序/特权态调用）
 *  @{ */

/**
* @brief 中断中释放信号量（不阻塞、不引起切换）
* @param handle 信号量句柄
* @return 0=成功，负值=失败
* @note 该接口直接在内核态执行，不经 SVC，只允许中断服务程序调用。
*/
int32  arkrtos_sem_post_from_isr(int32 handle);

/**
* @brief 中断中触发事件
* @param handle 事件句柄
* @return 0=成功，负值=失败
*/
int32  arkrtos_event_set_from_isr(int32 handle);

/**
* @brief 中断中发送消息
* @param handle    消息队列句柄
* @param buf       消息缓冲区
* @param len_words 消息长度（字）
* @return 0=成功，负值=失败
*/
int32  arkrtos_mq_send_from_isr(int32 handle, void *buf, int32 len_words);

/**
* @brief 中断中直接从消息队列取一条消息
* @param handle    消息队列句柄
* @param buf       接收缓冲区
* @param len_words 缓冲区容量（字）
* @return >0=实际取到的字数；负值=队列空/参数错（空队列不登记、不等待）
* @note 与 send 版对称：唤醒的发送者只置 READY，切换交给下一次调度。
*       有了它，ISR 不必再「置标志 -> 唤醒线程 -> 线程 recv」多绕一跳。
*/
int32  arkrtos_mq_recv_from_isr(int32 handle, void *buf, int32 len_words);
/** @} */

/** @defgroup appirq App 注册中断（ARKRTOS_USE_APP_IRQ=1，默认关）
 *  @details 未特权 App 用 SVC 0x24 把一条中断线挂到自己的 PLV3 处理器上。
 *           中断里只置位，另有一条内核服务任务经 SEC-G08 upcall 在 App 的
 *           PLV3 上下文里执行处理器；处理器与普通 App 代码同权，越权访问
 *           照样地址错。边界见 docs/同步原语与令牌守恒.md §5.11。
 *  @{ */

/* 返回码：内核编译单元由 arkrtos_irq.h 定义同名宏，这里 #ifndef 兜一份，
 * 让只包含 arkrtos.h 的 App 也能拿到这些名字（与同步原语返回码同做法）。 */
#ifndef ARKRTOS_APP_IRQ_OK
#define ARKRTOS_APP_IRQ_OK              0
#endif
#ifndef ARKRTOS_APP_IRQ_ERR_PARAM
#define ARKRTOS_APP_IRQ_ERR_PARAM     (-1)   /* 空处理器 / 非法参数 */
#endif
#ifndef ARKRTOS_APP_IRQ_ERR_PERM
#define ARKRTOS_APP_IRQ_ERR_PERM      (-2)   /* 非 PLV3，或处理器不在自己的代码区 */
#endif
#ifndef ARKRTOS_APP_IRQ_ERR_BUSY
#define ARKRTOS_APP_IRQ_ERR_BUSY      (-3)   /* 这条线已被注册 */
#endif
#ifndef ARKRTOS_APP_IRQ_ERR_NOSLOT
#define ARKRTOS_APP_IRQ_ERR_NOSLOT    (-4)   /* 注册表已满 */
#endif
#ifndef ARKRTOS_APP_IRQ_ERR_NOAREA
#define ARKRTOS_APP_IRQ_ERR_NOAREA    (-5)   /* 该空间没有 upcall 区，无法隔离执行 */
#endif
#ifndef ARKRTOS_APP_IRQ_ERR_RANGE
#define ARKRTOS_APP_IRQ_ERR_RANGE     (-6)   /* 线号越界 */
#endif

#if (ARKRTOS_USE_APP_IRQ == 1)
/**
* @brief 为当前 App 注册一条中断线
* @param irq     线号（0 .. arkrtos_irq_max()-1）
* @param handler App 侧处理器 `int (*)(int irq, void *arg)`，VA 必须落在调用者
*                自己的代码窗口内
* @param arg     传给处理器的参数（设备上下文 VA，落在 App 窗口内）
* @return ARKRTOS_APP_IRQ_OK 或负错误码（见上）
* @note 只有 PLV3 调用者能注册。同一空间只有一条 upcall 在跑：处理器正在跑时
*       又来中断会被合并（只置 pending、计入 coalesced），不排队、不并发；处理器
*       不得依赖 TLS、不得长时间阻塞（占用的是 App 的 upcall 线程）。
*/
int32  arkrtos_app_irq_register(uint32 irq, int (*handler)(int irq, void *arg), void *arg);

/**
* @brief 注销当前 App 注册的一条中断线
* @param irq 线号
* @return ARKRTOS_APP_IRQ_OK 或负错误码
* @note 只允许注册它的那个空间调用；进程退出时由内核自动摘线。
*/
int32  arkrtos_app_irq_unregister(uint32 irq);
#endif /* ARKRTOS_USE_APP_IRQ == 1 */
/** @} */

/** @defgroup crit 调度器锁（用户态临界区）
 *  @{ */

/**
* @brief 进入临界区（禁止任务切换，不关闭中断）
* @details 相当于 RT-Thread 的 rt_enter_critical，支持嵌套调用。
*          适用于保护较长的共享数据访问，开销小于关中断。
* @note 临界区内禁止调用阻塞接口（如 wait/sem_wait），
*       否则阻塞请求会被忽略并记录一条 ARKRTOS_FAULT_SCHEDLOCK 故障记录。
*/
void   arkrtos_sched_lock(void);

/**
* @brief 退出临界区
* @note 须与 arkrtos_sched_lock 成对调用；计数归零时恢复任务切换。
*/
void   arkrtos_sched_unlock(void);

/**
* @brief 查询调度器锁嵌套层数
* @return 当前嵌套层数（0 表示未处于临界区）
*/
int32  arkrtos_sched_lock_count(void);
/** @} */

/** @defgroup stack 任务栈使用量分析
 *  @{ */

/**
* @brief 查询任务栈使用峰值
* @param task_id 任务号（从 1 开始）
* @param out3    用户缓冲区（3 个字）：
*                [0]=栈总字节数，[1]=峰值已用字节数，[2]=剩余字节数
* @return 0=成功，-1=参数非法
* @details 采用两种手段并取较大值：栈填充图案扫描 + 上下文切换最低栈指针记录。
*          建议按峰值用量保留 30% 以上余量再减小任务栈配置。
* @note 需开启 ARKRTOS_USE_STACK_USAGE 配置。
*/
int32  arkrtos_task_stack_info(int32 task_id, uint32 *out3);
/** @} */

/** @defgroup appmgr App 镜像与分区管理
 *  @{ */

/**
* @brief 从设备加载 App 镜像到空闲槽位
* @param dev       已打开的设备句柄（数据从镜像头开始）
* @param image_len 期望镜像总长（含头），传 0 表示由镜像头决定
* @return 成功返回槽位号(>=0)，失败返回负错误码（见 arkrtos_loader.h）
* @note 镜像会先擦后写并做 CRC 回读校验。
*/
int32  arkrtos_app_load(int32 dev, uint32 image_len);

/**
* @brief 启动槽位中的 App
* @param slot 槽位号
* @return 成功返回任务号(>0)，失败返回负错误码
*/
int32  arkrtos_app_start(uint32 slot);

/**
* @brief 停止槽位中的 App（镜像保留在 Flash）
* @param slot 槽位号
* @return 0=成功，负值为错误码
*/
int32  arkrtos_app_stop(uint32 slot);

/**
* @brief 查询槽位状态
* @param slot 槽位号
* @return 0=空（EMPTY）,1=已加载（LOADED）,2=运行中（RUNNING）；
*         槽位非法返回 0xffffffff
*/
uint32 arkrtos_app_status(uint32 slot);

/**
* @brief 从设备安装驱动镜像到驱动区
* @param dev       已打开的设备句柄（数据从镜像头开始）
* @param image_len 期望镜像总长（含头），传 0 表示由镜像头决定
* @return 成功返回驱动槽位号（>=0），负值为错误码（见 arkrtos_loader.h）
* @note 镜像头的 type 必须为驱动（ARKRTOS_APP_TYPE_DRIVER）；
*       镜像头的 load_addr 必须等于某个驱动槽位基址，写入前只擦除该槽区间。
*/
int32  arkrtos_driver_load(int32 dev, uint32 image_len);

/** @defgroup thread 用户态线程服务（SVC 0x1B）
 *  @{
 */

/**
* @brief 在当前 App/驱动的 RAM 里创建一个线程
* @param entry      线程入口，必须位于调用者自己的固件窗口内
* @param stack      栈底地址，整段栈必须位于调用者自己的 RAM 窗口内
* @param stack_size 栈字节数（最小 128）
* @param priority   内核优先级（1~254，数值越小越高；255 是调度器哨兵，会被拒绝）
* @param period_ms  0 = 事件驱动（默认）；非 0 = 周期任务
* @return 任务号（>0），失败返回负值
* @note 内核只接受"调用者自己的"入口与栈：不能借别人的 RAM 建栈，
*       也不能把入口指到内核或别的 App 里去。
*/
int32  arkrtos_thread_create(void (*entry)(void), void *stack, uint32 stack_size,
                           uint32 priority, uint32 period_ms);

/**
* @brief 取当前线程的内核任务号
* @return 任务号（>0）；在内核自带任务上返回 0
*/
int32  arkrtos_thread_self(void);

/**
* @brief 结束当前线程，不再返回
*/
void   arkrtos_thread_exit(void);

/**
* @brief 带退出码结束当前线程（U-8），不再返回
* @param code 退出码；shell 的 exec 会把它打出来（exit code N）
* @note 只有走这条路径才有可读的退出码；arkrtos_thread_exit() 不写码，
*       接收方据此区分「结束了」与「以 0 结束」
*/
void   arkrtos_thread_exit_code(int32 code);
/** @} */

/** @} */


/** @defgroup file 文件服务（SVC 0x1C）
 *  @{ */

/*
* The file system lives in the kernel; an App only sees paths. Every call
* is path based (open / move the bytes / close), so no kernel side handle
* survives the call and nothing has to be cleaned up when an App is
* stopped. Mounting and formatting stay with the shell and the kernel -
* an App can use the volume that is already mounted, nothing else.
*
* Errors: 0 on success, a negative value on failure. Values at or below
* -1000 are Ark RTOS codes (see arkrtos_fs.h), anything above is a littlefs
* error passed through as-is, so print the number instead of guessing a
* cause.
*/

/**
* @brief Write a whole file (create or truncate).
* @param path absolute path inside the mounted volume, e.g. "/cfg/a.txt"
* @param data bytes to write (may be NULL when len is 0)
* @param len  byte count, 0 creates an empty file
* @return 0 on success, negative error code on failure
*/
int32  arkrtos_file_write(const char *path, const void *data, uint32 len);

/**
* @brief Read a whole file into a buffer of the caller's own RAM.
* @param path absolute path inside the mounted volume
* @param buf  destination buffer
* @param max  capacity of that buffer in bytes
* @return bytes read (>= 0), or a negative error code
*/
int32  arkrtos_file_read(const char *path, void *buf, uint32 max);

/**
* @brief Remove a file.
* @return 0 on success, negative error code on failure
*/
int32  arkrtos_file_remove(const char *path);

/**
* @brief Size and type of one entry.
* @param path   absolute path
* @param size   receives the size in bytes (may be NULL)
* @param is_dir receives 1 for a directory, 0 for a file (may be NULL)
* @return 0 on success, negative error code on failure
*/
int32  arkrtos_file_stat(const char *path, uint32 *size, uint32 *is_dir);

/**
* @brief Capacity and usage of the mounted volume.
* @param total receives the total bytes
* @param used  receives the used bytes
* @return 0 on success, -1 when no volume is mounted
*/
/**
 * @brief Report in, and optionally declare how often this image will do so.
 * @param period_ms 0 = withdraw the contract; otherwise the longest gap the
 *        image promises to keep, in milliseconds. Must be >= 100 ms: a shorter
 *        promise cannot be checked by sampling, and the kernel refuses it
 *        rather than watch the image against numbers it cannot verify.
 * @return 0 accepted, -1 refused (bad period, or no slot to attribute it to).
 * @note The kernel checks the window only while this task is runnable; a task
 *       blocked in a kernel wait is exempt. A periodic task that never calls
 *       this is reported by `guard` as "no contract" - not as healthy.
 */
int32  arkrtos_heartbeat(uint32 period_ms);

int32  arkrtos_file_info(uint32 *total, uint32 *used);

/**
* @brief Mount the default volume (the same call as `fs mount`).
* @return 0 on success, negative error code on failure
* @note A mount does not survive a reset, so an App that needs the
*       volume asks for it instead of assuming it is still there.
*/
int32  arkrtos_file_mount(void);

/**
* @brief Release the mounted volume.
* @return 0 on success, negative error code on failure
*/
int32  arkrtos_file_unmount(void);

/**
* @brief Read len bytes starting at off, past EOF just stops short.
* @param path  absolute path inside the mounted volume
* @param buf   destination buffer
* @param len   bytes wanted
* @param off   byte offset to start from
* @return bytes read (>= 0), or a negative error code
* @note Same units as arkrtos_file_read(): the count comes back in the
       return value, so a short read is visible without an extra out
       parameter an App could leave NULL.
*/
int32  arkrtos_file_read_at(const char *path, void *buf, uint32 len, uint32 off);

/**
* @brief Rename or move one entry.
* @return 0 on success, negative error code on failure
*/
int32  arkrtos_file_rename(const char *from, const char *to);

/**
* @brief List entry names of a directory into a caller buffer.
* @param dir      absolute path, "/" for the volume root
* @param out      destination buffer
* @param out_size capacity of that buffer in bytes
* @param count    receives how many names were stored (may be NULL)
* @return 0 on success, negative error code on failure
* @note Names are stored back to back, each NUL terminated, and a
*       name that does not fit in full is left out rather than cut.
*       The App gets a flat list of names, no types and no sizes.
*/
int32  arkrtos_file_list_names(const char *dir, char *out, uint32 out_size,
                             uint32 *count);

/**
* @defgroup path The VFS namespace: open / read / write / stat / dirent
*  @{
*/

/*
* The group above works on one volume and eats a whole file per call. This
* one is the namespace the whole board lives in, and it keeps a handle open
* between calls - which is what a POSIX style program actually expects:
*
*     h = arkrtos_path_open("/mnt/nor/a.txt",
*                         ARKRTOS_PATH_O_RDWR | ARKRTOS_PATH_O_CREAT);
*     if (h >= 0) { arkrtos_path_write(h, "hi", 2); arkrtos_path_close(h); }
*
* The tree:
*     /             volatile scratch area (ramfs, gone on reset)
*     /dev          the device registry, so /dev/uart0 opens like a file
*     /mnt/<name>   a persistent volume, mounted explicitly by the shell
*
* Paths must be absolute. A handle belongs to the task that opened it:
* another task cannot use it, and the kernel hands it back when the owner
* exits or is killed, so a crashed App does not keep the kernel's handle
* table (a small, fixed array) occupied.
*
* Errors: 0 on success, a negative value on failure. -1..-15 are the VFS
* error codes (no such file, is a directory, read only, ...); print the
* number rather than guessing a cause. -12 (ENOSYS) specifically means this
* build has no VFS at all - not "your path is missing".
*/

/* Open flags and seek origins. The values are POSIX's (the kernel pins its
 * own copy to the same numbers), so an App that also uses the POSIX layer
 * can pass <fcntl.h>'s O_* / SEEK_* straight through. */
#define ARKRTOS_PATH_O_RDONLY     (0x0000u)
#define ARKRTOS_PATH_O_WRONLY     (0x0001u)
#define ARKRTOS_PATH_O_RDWR       (0x0002u)
#define ARKRTOS_PATH_O_ACCMODE    (0x0003u)
#define ARKRTOS_PATH_O_CREAT      (0x0004u)
#define ARKRTOS_PATH_O_TRUNC      (0x0008u)
#define ARKRTOS_PATH_O_APPEND     (0x0010u)
#define ARKRTOS_PATH_O_DIRECTORY  (0x0020u)

#define ARKRTOS_PATH_SEEK_SET     (0u)
#define ARKRTOS_PATH_SEEK_CUR     (1u)
#define ARKRTOS_PATH_SEEK_END     (2u)

/* File type bits in arkrtos_path_stat()'s mode - the usual POSIX S_IFMT set. */
#define ARKRTOS_PATH_S_IFCHR      (0x2000u)
#define ARKRTOS_PATH_S_IFDIR      (0x4000u)
#define ARKRTOS_PATH_S_IFREG      (0x8000u)
#define ARKRTOS_PATH_S_IFMT       (0xF000u)

/** @brief Longest accepted namespace path, NUL included. */
#define ARKRTOS_PATH_MAX          (64u)

/**
* @brief Open a file (or a directory) at an absolute namespace path.
* @param path  absolute path, e.g. "/mnt/nor/a.txt" or "/dev/uart0"
* @param flags ARKRTOS_PATH_O_* combination
* @return a handle (>= 0) on success, a negative error code on failure
* @note Directories open read only and take ARKRTOS_PATH_O_DIRECTORY; they are
*       there for arkrtos_path_readdir(). Writing a directory is refused
*       rather than quietly ignored. A path that is neither in / nor under a
*       mounted point fails - the namespace does not invent a volume.
*/
int32  arkrtos_path_open(const char *path, uint32 flags);

/**
* @brief Read from the current offset.
* @return bytes read (0 at end of file), or a negative error code
*/
int32  arkrtos_path_read(int32 handle, void *buf, uint32 len);

/**
* @brief Write at the current offset.
* @return bytes written, or a negative error code
* @note The volume underneath allows one writer at a time; a second writer
*       gets -15 (busy) instead of a partial write.
*/
int32  arkrtos_path_write(int32 handle, const void *buf, uint32 len);

/**
* @brief Move the read/write offset.
* @param whence ARKRTOS_PATH_SEEK_SET / _CUR / _END
* @return the new absolute offset (>= 0); a negative error code on failure,
*         in which case the offset is left where it was. Seeking past the end
*         of file is allowed (POSIX); whether anything can be written there is
*         up to the filesystem. The value is the offset the kernel tracks, so
*         it is the same on every volume - never read a file system's own
*         seek return value through this facade.
*/
int32  arkrtos_path_seek(int32 handle, int32 off, uint32 whence);

/**
* @brief Take the next entry of a directory opened with ARKRTOS_PATH_O_DIRECTORY.
* @param name      buffer for one entry name (no path, one level only)
* @param name_size capacity of that buffer, including the NUL
* @param mode      receives the file type bits (ARKRTOS_PATH_S_IF*), may be NULL
* @param size      receives the file size in bytes, may be NULL
* @return 0 = got one; 1 = the directory is exhausted (NOT an error); negative
*         = a real error. A name that does not fit is reported as -13 rather
*         than handed back cut short.
*/
int32  arkrtos_path_readdir(int32 handle, char *name, uint32 name_size,
                          uint32 *mode, uint32 *size);

/**
* @brief Return a handle to the kernel. Works for files and directories.
* @return 0 on success, a negative error code on failure
*/
int32  arkrtos_path_close(int32 handle);

/**
* @brief Type and size of a path, without opening it.
* @param size receives the size in bytes (may be NULL)
* @param mode receives the type bits (may be NULL)
* @return 0 on success, a negative error code on failure
*/
int32  arkrtos_path_stat(const char *path, uint32 *size, uint32 *mode);

/**
* @brief Remove one file.
* @return 0 on success, a negative error code on failure
* @note Files only: this is not the way to remove a directory.
*/
int32  arkrtos_path_unlink(const char *path);

/**
* @brief Create a directory, one level deep; the parent must exist.
* @return 0 on success, a negative error code on failure
*/
int32  arkrtos_path_mkdir(const char *path);

/**
* @brief Remove an empty directory. A file needs arkrtos_path_unlink, and
*        a non-empty directory is refused, so nothing is lost silently.
* @return 0 on success, a negative error code on failure
*/
int32  arkrtos_path_rmdir(const char *path);

/**
* @brief Rename or move a path inside one mount.
* @return 0 on success, a negative error code on failure. A rename across
*         two mount points is refused (-12) rather than done as a copy.
*/
int32  arkrtos_path_rename(const char *old_path, const char *new_path);

/**
* @brief Set the length of a file by path (POSIX truncate).
* @param path absolute namespace path
* @param size new length; shrinking drops the tail, growing fills with 0
* @return 0 on success, a negative error code on failure
* @note A missing path is -1 (no such file): this call never creates one.
*       A directory is refused (-5). Nothing is left half done: the length
*       either changed or the call reported why.
*/
int32  arkrtos_path_truncate(const char *path, uint32 size);

/**
* @brief Set the length of an open file (POSIX ftruncate).
* @param handle a handle from arkrtos_path_open()
* @param size   new length
* @return 0 on success, a negative error code on failure
* @note The offset is left where it was (POSIX); a position past the new end
*       is not an error, the next read just reports end of file.
*/
int32  arkrtos_path_ftruncate(int32 handle, uint32 size);

/** @} */

#ifdef __cplusplus
}
#endif
#endif
