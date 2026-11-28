/**
* @brief Ark RTOS 同步原语定义（内核内部头文件）
* @details 定义计数信号量与互斥锁的对象结构及内核内部接口。
*          信号量用于控制对有限资源的访问，互斥锁用于互斥保护并支持优先级继承。
*          二者都维护一个等待者列表，释放时优先唤醒优先级最高的等待任务。
*          应用一般通过 SDK 或 arkrtos.h 使用，不直接包含本文件。
* @author xw
* @date 2026.05.30
*/

#ifndef __ARKRTOS_SYNC_H__
#define __ARKRTOS_SYNC_H__

#ifdef __cplusplus
extern "C" {
#endif
#include "arkrtos_def.h"
#include "arkrtos_task.h"
#include "arkrtos_config.h"

/* 返回码：值不得单独修改（多个名字共用 -1 是有意的，分名只为表意）。
 * 注意 ARKRTOS_SYNC_ERR_TIMEOUT(-2) 是等待超时；WAITER_DUP(-2) 是
 * "已经在等待队列里"的同值不同义哨兵。 */
#define ARKRTOS_SYNC_ERR_PARAM     (-1)   /* 句柄/下标/输出指针非法 */
#define ARKRTOS_SYNC_ERR_HANDLE    (-1)   /* 句柄不是该类型的对象 */
#define ARKRTOS_SYNC_ERR_STATE     (-1)   /* 对象未创建 / 已被删除 */
#define ARKRTOS_SYNC_ERR_CONTEXT   (-1)   /* 当前任务不可用 / 未能进入阻塞 */
#define ARKRTOS_SYNC_ERR_NOSLOT    (-1)   /* 对象表已满 */
#define ARKRTOS_SYNC_ERR_NOSPACE   (-1)   /* 等待队列已满，登记不上等待者 */
#define ARKRTOS_SYNC_ERR_NOTFOUND  (-1)   /* 摘除时该任务不在等待队列里 */
#define ARKRTOS_SYNC_ERR_RECURSIVE (-1)   /* 同一任务重复加锁（不支持递归） */
#define ARKRTOS_SYNC_ERR_OWNER     (-1)   /* 非持有者解锁 */
#define ARKRTOS_SYNC_WAITER_DUP    (-2)   /* 同一任务已在等待队列里（等价于登记成功） */


typedef struct {
    char   name[8];
    int32  count;                                       /* 计数值：>0 表示可用资源数，0 表示需排队等待 */
    uint8  used;                                        /* 该对象是否已被占用 */
    int32  creator_id;                                  /* creator task id; 0 = kernel. Dropped together with its creator's image */
    arkrtos_task_t *waiters[ARKRTOS_WQ_SLOTS];      /* 等待者列表 */
} arkrtos_sem_obj_t;

typedef struct {
    char   name[8];
    arkrtos_task_t *owner;                                /* 当前持有者，0 表示未上锁 */
    uint8  used;                                        /* 该对象是否已被占用 */
    uint8  orig_priority;                               /* 持有者原始优先级，用于优先级继承后恢复 */
    uint8  recursive;                                   /* 1 = 递归锁；只有 ARKRTOS_USE_MTX_RECURSIVE=1 才会被置位 */
    uint8  nest;                                        /* 递归深度：0 = 未上锁，1 = 第一次持有 */
    int32  creator_id;                                  /* creator task id; 0 = kernel. Dropped together with its creator's image */
    arkrtos_task_t *waiters[ARKRTOS_WQ_SLOTS];      /* 等待者列表 */
} arkrtos_mtx_obj_t;

typedef struct {
    char   name[8];
    uint8  used;                                        /* 该对象是否已被占用 */
    int32  creator_id;                                  /* creator task id; 0 = kernel */
    arkrtos_task_t *waiters[ARKRTOS_WQ_SLOTS];      /* 等待者列表（signal 按优先级挑一个） */
} arkrtos_cond_obj_t;

void  arkrtos_sync_module_init(void);

int32 arkrtos_sem_create_internal(const char *name, int32 init_count);
int32 arkrtos_sem_wait_internal(int32 handle, int32 timeout_ms);
int32 arkrtos_sem_post_internal(int32 handle);
/* 中断侧 post：实现就是 post_internal（不阻塞、不切任务）。arkrtos.h 里有
 * 声明，模块头此前漏了，定义它的 TU 因此看不见原型。 */
int32 arkrtos_sem_post_from_isr(int32 handle);
int32 arkrtos_sem_delete_internal(int32 handle);

int32 arkrtos_mtx_create_internal(const char *name);
#if (ARKRTOS_USE_MTX_RECURSIVE == 1)
/* 递归互斥锁：同一任务可重复加锁，nest 计数；解锁到 nest==0 才真正释放。
 * 可递归是创建时决定的属性——普通锁重复加锁仍然返回 RECURSIVE(-1)。 */
int32 arkrtos_mtx_create_recursive_internal(const char *name);
#endif
int32 arkrtos_mtx_lock_internal(int32 handle, int32 timeout_ms);
int32 arkrtos_mtx_unlock_internal(int32 handle);
int32 arkrtos_mtx_delete_internal(int32 handle);

int32 arkrtos_cond_create_internal(const char *name);
/* timeout_ms == (uint32)-1 表示无限等待；返回值见 ARKRTOS_SYNC_ERR_x。
 * 约定：调用者必须持有 mtx；函数返回时（含超时）一定重新持有它。 */
int32 arkrtos_cond_wait_internal(int32 cond_handle, int32 mtx_handle, int32 timeout_ms);
int32 arkrtos_cond_signal_internal(int32 handle);
int32 arkrtos_cond_broadcast_internal(int32 handle);
int32 arkrtos_cond_delete_internal(int32 handle);
/* User-mode condition variable, three steps: enqueue (idempotent) -> poll
 * ("am I still queued?") -> abort.  Never blocks on the kernel side. */
int32 arkrtos_cond_enqueue_internal(int32 cond_handle);
int32 arkrtos_cond_poll_internal(int32 cond_handle);
int32 arkrtos_cond_abort_internal(int32 cond_handle);

/* 任务下线收尸：把任务从所有信号量/互斥锁的等待队列摘除，
 * 并把它持有的互斥锁移交给优先级最高的等待者（无等待者则释放）。
 * 调用方需自行保证临界区；一般经 arkrtos_task_release_resources() 调用。 */
void  arkrtos_sync_release_task(int32 task_id);

/* Diagnostics for the token-conservation rules (defined in arkrtos_sync.c). */
extern volatile uint32 arkrtos_diag_sync_ghost;
extern volatile uint32 arkrtos_diag_sync_dup;
extern volatile uint32 dbg_sem_ghost_cnt;
extern volatile uint32 dbg_sem_ghost_idx;
extern volatile uint32 dbg_sem_ghost_tid;
extern volatile uint32 dbg_sem_to_cnt;
extern volatile uint32 dbg_sem_appq_hit;   /* user-mode registrations */
/* Read-only debug view of one table row.  Filled by the getters below; the
 * shell does the formatting so this header stays free of printing.  waiter_id
 * is the 1 based task id. */
typedef struct
{
    uint8  used;
    int32  creator_id;
    int32  owner_id;                     /* mutex only, 0 = free            */
    int32  count;                        /* semaphore tokens, 0 otherwise   */
    int32  nwait;                        /* registered waiters              */
    uint32 waiter_id[ARKRTOS_WQ_SLOTS];
} arkrtos_sync_dbg_row_t;

/* Copies row idx into out.  Returns 0 on success, -1 when idx is out of
 * range for that table.  Read only, so it never disturbs the objects. */
int32 arkrtos_sync_sem_debug(int32 idx, arkrtos_sync_dbg_row_t *out);
/* Event ledger for one semaphore: posts actually delivered to it, tokens
 * taken by the count>0 fast path, and registrations in its waiter queue
 * with the last registering task id.  Read only; the shell reports it
 * next to the object table. */
void arkrtos_sync_sem_trace(int32 idx, uint32 *posts, uint32 *takes,
                          uint32 *queued, uint32 *last_waiter);
/* Hand off details of the last post that woke somebody on this object:
 * the task id it woke and the reason bits it wrote.  A joiner that never
 * comes back needs the receiver side proved too, not just the sender. */
void arkrtos_sync_sem_handoff(int32 idx, uint32 *woke, uint32 *reason,
                            uint32 *pendsv_also);
/* How many waiters were sitting in this object's queue at the moment of
 * the last post, sampled just before it popped one.  Together with posts
 * and woke it separates 'the token went to the count because nobody was
 * queued' from 'somebody was queued and the pop still lost him'. */
uint32 arkrtos_sync_sem_qbefore(int32 idx);
int32 arkrtos_sync_mtx_debug(int32 idx, arkrtos_sync_dbg_row_t *out);
int32 arkrtos_sync_cond_debug(int32 idx, arkrtos_sync_dbg_row_t *out);
uint32 arkrtos_sync_sem_num(void);
uint32 arkrtos_sync_mtx_num(void);
uint32 arkrtos_sync_cond_num(void);

#if (ARKRTOS_USE_WAITMULTI == 1)
/* 多对象探测用的只读「就绪」查询：1=就绪 / 0=未就绪 / -1=句柄不可用。
 * 都不消费令牌、不改对象状态。信号量的就绪是 count>0；互斥锁的就绪是
 * owner==0（即「现在能加上」）。注意：有等待者排队时令牌/锁在探测之后
 * 可能先被队首拿走，探测只代表「此刻可满足」。 */
int32 arkrtos_sem_ready_internal(int32 handle);
int32 arkrtos_mtx_ready_internal(int32 handle);
#endif /* ARKRTOS_USE_WAITMULTI == 1 */


#ifdef __cplusplus
}
#endif

#endif
