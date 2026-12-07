/**
* @file test_smp_symmetric_host.c
* @brief arkrtos_smp_symmetric.c 的宿主用例：全局内核锁的语义
* @details 被验的是锁本身，不是"两核真的撞上了"（那只能靠 QEMU/真板）：
*            1. 空闲态读数（depth 0 / held 0 / owner 空闲）；
*            2. 重入：同核第二次 enter 只加深嵌套，不改变持有者；
*            3. 非持有核的 leave 是空操作，不能替换掉别人的锁；
*            4. release_all 返回释放前深度并真的放掉；restore 拿回同一深度；
*            5. 读数：[0] 只数最外层、[1] 数重入、[6]/[7] 跟随持有者；
*            6. 每核运行登记的编码（任务号 + 1，0 = 没跑）与
*               busy_elsewhere 的下标→任务号换算；
*            7. 深度存还：switch_out 存「任务自己的深度」（入口那层不存），
*               trap 版 switch_in 连入口层一起恢复、就地切换版不恢复；
*            8. 亲和性：默认全核、空/越界掩码拒绝、特权任务硬钉 CPU0、
*               自迁移标记读后清零；
*            9. 槽位复用复位与父子继承（不继承"上一个占这个坑的任务"，只
*               继承父；继承时若孩子已在被禁的核上，顺手打自迁移标记）；
*            10. 启动门闩 go/is_go 幂等。
*
*          明确没验证：真并发自旋、跨核内存序、持锁期间被换下的**现场**
*          恢复（帧里的 ERA/SP/PRMD）—— 前两条需要两个真核，第三条需要
*          端口层的帧切换，由 QEMU `-smp 2` 夹具覆盖。
*
* @author xw
*/
#include <stdio.h>
#include <string.h>

#include "arkrtos_smp_symmetric.h"
#include "arkrtos_hal.h"
#include "arkrtos_cfg.h"
#include "arkrtos_task.h"

/* 模块只读任务表的 is_priv 一个字段；宿主上没人填表，给它一份全零静态表。
 * 需要非特权/特权两种任务时在用例里就地改这一份。 */
arkrtos_task_t arkrtos_task_table[ARKRTOS_TASK_MAX_NUM];

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)

static int g_checks;
static int g_fails;

#define CK(cond)                                                          \
    do {                                                                  \
        g_checks++;                                                       \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            g_fails++;                                                    \
        }                                                                 \
    } while (0)

#define CK_I(got, want)                                                   \
    do {                                                                  \
        long g_ = (long)(got);                                            \
        long w_ = (long)(want);                                           \
        g_checks++;                                                       \
        if (g_ != w_) {                                                   \
            printf("FAIL %s:%d  got %ld want %ld\n", __FILE__, __LINE__,  \
                   g_, w_);                                               \
            g_fails++;                                                    \
        }                                                                 \
    } while (0)

/* ---- port 桩：CPU 号可切换，其余是空操作 ---- */
static uint32 g_cpu;

uint32 arkrtos_port_cpu_id(void)          { return g_cpu; }
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect,
                               uint32 new_value)
{
    if (*p_addr != expect) { return 0u; }
    *p_addr = new_value;
    return 1u;
}
void arkrtos_port_spin_hint(void) { }
void arkrtos_port_dmb(void)       { }

int main(void)
{
    uint32 st[8];

    g_cpu = 0u;

    /* 1. 空闲态 */
    CK_I(arkrtos_smp_bkl_depth(), 0);
    CK_I(arkrtos_smp_bkl_held(), 0);

    /* 2. 第一次拿锁 */
    CK_I(arkrtos_smp_bkl_enter(), 1);
    CK_I(arkrtos_smp_bkl_held(), 1);
    CK_I(arkrtos_smp_bkl_stat(st), 0);
    CK_I(st[6], 0);                 /* owner = cpu0 */
    CK_I(st[7], 1);

    /* 3. 重入 */
    CK_I(arkrtos_smp_bkl_enter(), 2);
    CK_I(arkrtos_smp_bkl_depth(), 2);
    CK_I(arkrtos_smp_bkl_stat(st), 0);
    CK_I(st[0], 1);                 /* 最外层只记 1 次 */
    CK_I(st[1], 1);                 /* 重入记 1 次 */
    CK_I(st[5], 2);                 /* 最大嵌套 2 */

    /* 4. 非持有核：看不到别人的锁，leave 不能替别人放 */
    g_cpu = 1u;
    CK_I(arkrtos_smp_bkl_depth(), 0);
    CK_I(arkrtos_smp_bkl_held(), 0);
    arkrtos_smp_bkl_leave();
    g_cpu = 0u;
    CK_I(arkrtos_smp_bkl_depth(), 2);   /* 持有者仍是 cpu0 */

    /* 5. release_all / restore */
    CK_I(arkrtos_smp_bkl_release_all(), 2);
    CK_I(arkrtos_smp_bkl_held(), 0);
    CK_I(arkrtos_smp_bkl_stat(st), 0);
    CK_I(st[6], 0xFFFFFFFFu);

    arkrtos_smp_bkl_restore(2);
    CK_I(arkrtos_smp_bkl_depth(), 2);
    arkrtos_smp_bkl_restore(0);        /* depth 0 是空操作 */
    CK_I(arkrtos_smp_bkl_depth(), 2);

    /* 6. 逐层放掉 */
    arkrtos_smp_bkl_leave();
    CK_I(arkrtos_smp_bkl_depth(), 1);
    arkrtos_smp_bkl_leave();
    CK_I(arkrtos_smp_bkl_depth(), 0);
    CK_I(arkrtos_smp_bkl_held(), 0);

    /* 7. 边界 */
    CK_I(arkrtos_smp_bkl_stat(0), -1);

    /* ---- 8. 每核运行登记：编码是任务号 + 1，0 = 没跑 ---- */
    CK_I(arkrtos_smp_sym_running(0), -2);      /* 复位后全零 = 没跑 */
    arkrtos_smp_sym_set_running(1u, 5);
    CK_I(arkrtos_smp_sym_running(1), 5);
    CK_I(arkrtos_smp_sym_running(0), -2);
    arkrtos_smp_sym_set_running(1u, -1);       /* 负数 = 清成没跑 */
    CK_I(arkrtos_smp_sym_running(1), -2);
    arkrtos_smp_sym_set_running((uint32)ARKRTOS_CPU_NUM, 0);   /* 越界核不写 */
    CK_I(arkrtos_smp_sym_running((uint32)ARKRTOS_CPU_NUM), -1);

    /* 9. busy_elsewhere：入参是 0 起下标，登记里是任务号 = 下标 + 1。
     *    所以「任务号 5 在 cpu1 上跑」对应下标 4：查 4 命中、查 5 不中。 */
    arkrtos_smp_sym_set_running(1u, 5);        /* 任务号 5 在 cpu1 上跑 */
    g_cpu = 0u;
    CK_I(arkrtos_smp_sym_busy_elsewhere(4), 1);
    CK_I(arkrtos_smp_sym_busy_elsewhere(5), 0);
    CK_I(arkrtos_smp_sym_busy_elsewhere(-1), 0);
    CK_I(arkrtos_smp_sym_busy_elsewhere((int32)ARKRTOS_TASK_MAX_NUM), 0);
    g_cpu = 1u;                                /* 本核就是 cpu1，不算"别的" */
    CK_I(arkrtos_smp_sym_busy_elsewhere(4), 0);
    g_cpu = 0u;
    arkrtos_smp_sym_set_running(1u, -1);

    /* 10. 深度存还：入口那层不存，两个恢复口径各管一条路径 */
    CK_I(arkrtos_smp_bkl_depth(), 0);
    (void)arkrtos_smp_bkl_enter();
    (void)arkrtos_smp_bkl_enter();             /* 深度 2：含入口层 */
    arkrtos_smp_sym_switch_out(3);             /* 存 2 - 1 = 1 */
    CK_I(arkrtos_smp_bkl_depth(), 0);
    CK_I(arkrtos_smp_sym_running(0), -2);      /* 还没恢复 */
    arkrtos_smp_sym_switch_in(3);              /* 任务 1 层 + 入口 1 层 */
    CK_I(arkrtos_smp_bkl_depth(), 2);
    CK_I(arkrtos_smp_sym_running(0), 3);
    arkrtos_smp_bkl_leave();
    arkrtos_smp_bkl_leave();
    CK_I(arkrtos_smp_bkl_depth(), 0);

    /* 就地切换路径：入口层已放掉、ertn 之后没人再 leave，只恢复任务自己那层 */
    (void)arkrtos_smp_bkl_enter();             /* 深度 1 = 入口层 */
    arkrtos_smp_sym_switch_out(7);             /* 存 0 */
    CK_I(arkrtos_smp_bkl_depth(), 0);
    arkrtos_smp_sym_switch_in_task(7);         /* 恢复 0 层，不补入口层 */
    CK_I(arkrtos_smp_bkl_depth(), 0);
    CK_I(arkrtos_smp_sym_running(0), 7);

    CK_I(arkrtos_smp_sym_stat(st), 0);
    CK_I(st[0], 1);                            /* 只有 cpu0 登记在跑 */
    CK_I(st[2], 2);                            /* 两次 switch_out */
    CK_I(st[3], 1);                            /* 只有第一次真的补了锁 */
    CK_I(arkrtos_smp_sym_stat(0), -1);

    /* 11. 亲和性：默认全核、非法掩码拒绝、特权任务硬钉 CPU0 */
    memset(arkrtos_task_table, 0, sizeof(arkrtos_task_table));
    CK_I(arkrtos_smp_sym_get_affinity(4), 3);  /* CPU_NUM=2 ⇒ 全允许 */
    CK_I(arkrtos_smp_sym_set_affinity(4, 2u), 0);
    CK_I(arkrtos_smp_sym_get_affinity(4), 2);
    CK_I(arkrtos_smp_sym_cpu_allowed(4, 1u), 1);
    CK_I(arkrtos_smp_sym_cpu_allowed(4, 0u), 0);
    CK_I(arkrtos_smp_sym_set_affinity(4, 0u), -1);   /* 空掩码 */
    CK_I(arkrtos_smp_sym_set_affinity(4, 4u), -1);   /* 越界位 */
    CK_I(arkrtos_smp_sym_set_affinity(-1, 1u), -1);
    CK_I(arkrtos_smp_sym_get_affinity(-1), 0);
    CK_I(arkrtos_smp_sym_set_affinity((int32)ARKRTOS_TASK_MAX_NUM, 1u), -1);

    CK_I(arkrtos_smp_sym_priv_pinned(2), 0);   /* 默认非特权 */
    arkrtos_task_table[2].is_priv = 1u;        /* 变成内核任务 */
    CK_I(arkrtos_smp_sym_priv_pinned(2), 1);
    CK_I(arkrtos_smp_sym_cpu_allowed(2, 1u), 0);   /* 硬边界：次核一律不许 */
    CK_I(arkrtos_smp_sym_cpu_allowed(2, 0u), 1);
    CK_I(arkrtos_smp_sym_set_affinity(2, 3u), -1); /* 想放宽到次核 ⇒ 拒绝 */
    CK_I(arkrtos_smp_sym_set_affinity(2, 1u), 0);
    CK_I(arkrtos_smp_sym_priv_pinned(-1), 1);   /* 非法下标按"只准 CPU0" */
    CK_I(arkrtos_smp_sym_priv_pinned((int32)ARKRTOS_TASK_MAX_NUM), 1);

    /* 12. 自迁移标记：跑着的核已不在掩码里就置位，读后清零 */
    arkrtos_smp_sym_set_running(1u, 9);        /* 任务号 9（下标 8）在 cpu1 上跑 */
    CK_I(arkrtos_smp_sym_set_affinity(8, 1u), 0);   /* 只准 cpu0 ⇒ cpu1 要迁走 */
    CK_I(arkrtos_smp_sym_take_migrate(1u), 1);
    CK_I(arkrtos_smp_sym_take_migrate(1u), 0);
    CK_I(arkrtos_smp_sym_take_migrate((uint32)ARKRTOS_CPU_NUM), 0);
    CK_I(arkrtos_smp_sym_set_affinity(8, 2u), 0);   /* 只准 cpu1，与运行核一致 */
    CK_I(arkrtos_smp_sym_take_migrate(0u), 0);
    arkrtos_smp_sym_set_running(1u, -1);

    /* 13. 槽位复用复位 / 父子继承（Linux：fork/clone 复制父的掩码，
     *     execve 保留；但**不**继承"上一个占这个坑的任务"） */
    CK_I(arkrtos_smp_sym_set_affinity(5, 2u), 0);
    CK_I(arkrtos_smp_sym_get_affinity(5), 2);
    arkrtos_smp_sym_affinity_reset(5);
    CK_I(arkrtos_smp_sym_get_affinity(5), 3);        /* 复位 = 全部核 */
    arkrtos_smp_sym_affinity_reset(-1);              /* 非法下标：静默不动 */
    arkrtos_smp_sym_affinity_reset((int32)ARKRTOS_TASK_MAX_NUM);

    CK_I(arkrtos_smp_sym_set_affinity(6, 1u), 0);
    CK_I(arkrtos_smp_sym_affinity_inherit(7, 6), 0);
    CK_I(arkrtos_smp_sym_get_affinity(7), 1);        /* 抄父的那一份 */
    CK_I(arkrtos_smp_sym_affinity_inherit(-1, 6), -1);
    CK_I(arkrtos_smp_sym_affinity_inherit(7, -1), -1);
    CK_I(arkrtos_smp_sym_get_affinity(7), 1);        /* 非法调用不改状态 */

    /* 孩子已经跑在次核上、而父的掩码只准 CPU0 ⇒ 继承时顺手打自迁移标记 */
    arkrtos_smp_sym_set_running(1u, 10);             /* 任务号 10（下标 9）在 cpu1 */
    CK_I(arkrtos_smp_sym_affinity_inherit(9, 6), 0);
    CK_I(arkrtos_smp_sym_get_affinity(9), 1);
    CK_I(arkrtos_smp_sym_take_migrate(1u), 1);
    CK_I(arkrtos_smp_sym_take_migrate(1u), 0);
    arkrtos_smp_sym_set_running(1u, -1);

    /* 14. 启动门闩：复位后不许次核参与调度，go 幂等 */
    CK_I(arkrtos_smp_sym_is_go(), 0);
    arkrtos_smp_sym_go();
    CK_I(arkrtos_smp_sym_is_go(), 1);
    arkrtos_smp_sym_go();
    CK_I(arkrtos_smp_sym_is_go(), 1);

    if (g_fails != 0)
    {
        printf("SMP-SYMMETRIC-HOST FAIL %d/%d\n", g_fails, g_checks);
        return 1;
    }

    printf("SMP-SYMMETRIC-HOST OK (%d checks)\n", g_checks);
    return 0;
}

#else

int main(void)
{
    printf("SMP-SYMMETRIC-HOST OK (off)\n");
    return 0;
}

#endif /* ARKRTOS_USE_SMP_SYMMETRIC == 1 */
