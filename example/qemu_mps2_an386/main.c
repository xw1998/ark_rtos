/**
* @file main.c
* @brief Ark RTOS 在 QEMU `mps2-an386`（Cortex-M4）上的验证示例
* @details 这是 ARM 家族在 QEMU 上的第一档 bring-up，被测链路只有三条，
*          每一条都给出可对账的读数：
*
*          1) **节拍**：SysTick 每 500 us 进一次异常（25 MHz / 500 us =
*             12500 个计数）。任务 A 每 500 ms 打印一次 tick 与 ms，
*             `d_tick` 必须稳定为 1000、`d_ms` 稳定为 500；
*          2) **任务切换**：A / B / idle 三方轮转，靠 PendSV 完成。
*             B 只在 A post 之后才打印，所以 B 的每一行都是「一次真实切换」；
*          3) **SVC 通路**：A 每轮调一次 arkrtos_get_time_ms()，它走 SVC 指令
*             进内核、读节拍、再返回 —— 读数与紧邻的本地换算对不上就会打出
*             SVC_MISMATCH。这是对本 port 的 SVC 栈帧解析（PC-2 取立即数）
*             唯一的端到端验证。
*
*          本档 MPU / 特权分离 / 文件系统 / Shell 全关（见板级配置），所以
*          这里没有它们的用例 —— 不是"跑过了"，是"这一档不测"。
*
* @note 启动顺序严格照 arkrtos_init.h 文件头的八步：
*       board_init → cfg_load → 注册任务 → irq_init → kernel_module_init
*       → start_idle（内部再起节拍并开门闩）
* @author xw
*/

#include "arkrtos_cfg.h"
#include "arkrtos_init.h"
#include "arkrtos_task.h"
#include "arkrtos_hal.h"
#include "arkrtos_sync.h"      /* 内核侧 *_internal 接口 */
#include "arkrtos_config.h"
#include "arkrtos.h"
#include "arkrtos_board.h"
#include "arkrtos_log.h"       /* 整行持锁：控制台是多写者共享的 */

/* ark_vm 档（USE_ARKVM=1）才引入的组件：VFS 命名空间、shell 控制台、
 * 以及开机自检要直接调用的 `vm` 命令入口。默认档一个都不编。 */
#if (ARKRTOS_USE_ARKVM == 1)
#include "arkrtos_vfs.h"
#include "arkrtos_shell.h"
#include "arkrtos_arkvm.h"
#include "hello_arkvm_blob.h"
#include "svc_demo_arkvm_blob.h"
#if (ARKVM_NO_LINUX != 1)
#include "lx_demo_arkvm_blob.h"
#endif
#endif

/* Cortex-M 的硬件异常帧只有 32 字节（不带 FPU 扩展帧时），内核侧的软件帧
 * 再存 R4-R11 与 EXC_RETURN，一个任务 1 KB 已经很宽裕；取 2 KB 与其它
 * QEMU 目标同档，避免"换个目标就换一套余量"的口径漂移。 */
#define TASK_STACK_WORDS     512u
#define IDLE_STACK_WORDS     256u

static uint32 s_stack_a[TASK_STACK_WORDS];
static uint32 s_stack_b[TASK_STACK_WORDS];
static uint32 s_idle_stack[IDLE_STACK_WORDS];

#if (ARKRTOS_USE_ARKVM == 1)
/* 存储自检任务：vfs_init + 把三份 blob 写进 ramfs，跑一次即阻塞。
 * 1 KB 够用（调用深度只有 vfs_write_file + ramfs 回调），给 2 KB 留余量。 */
static uint32 s_stack_fsvm[512u];
/* 自检任务：`vm info` + 两次 `vm run`，中间要过 VFS 读、控制台格式化。
 * 与 SoC 档同一读数口径：2 KB 实测不够，4 KB（Cortex-M 帧更小）留够余量。 */
static uint32 s_stack_vmdemo[1024u];
#endif

static int32 s_sem = -1;

/* 让读数本身可被观察，而不是"看起来在跑" */
static volatile uint32 s_a_rounds = 0u;
static volatile uint32 s_b_rounds = 0u;

/**
* @brief 任务 A：周期性打印节拍与毫秒时间，并释放一次信号量
*/
static void task_a(void)
{
    uint32 tick_prev = 0u;
    uint32 ms_prev   = 0u;
    uint32 round     = 0u;

    for(;;)
    {
        uint32 tick = arkrtos_kernel_get_tick();
        uint32 ms   = (tick * ARKRTOS_TICK_PERIOD_US) / 1000u;

        /* SVC 通路自检：两侧紧贴同一时刻取值，容差才只需要 ±1 ms（中间
         * 若隔着一整行打印，16550 上一轮就是 2~3 ms，会打出假失配）。
         * 两次读数都在取锁之前：整行锁只包打印，不横跨一次 SVC。 */
        uint32 ms_now = (arkrtos_kernel_get_tick() * ARKRTOS_TICK_PERIOD_US) / 1000u;
        uint32 ms_svc = arkrtos_get_time_ms();
        const char *p_svc = (ms_svc + 1u < ms_now || ms_now + 1u < ms_svc)
                            ? " SVC_MISMATCH" : " svc_ok";

        ARKRTOS_CONSOLE_PRINTF("[A] round=%lu tick=%lu d_tick=%lu ms=%lu d_ms=%lu ms_svc=%lu%s\n", (unsigned long)(round), (unsigned long)(tick), (unsigned long)(tick - tick_prev), (unsigned long)(ms), (unsigned long)(ms - ms_prev), (unsigned long)(ms_svc), p_svc);

        tick_prev = tick;
        ms_prev   = ms;
        round++;
        s_a_rounds++;

        (void)arkrtos_sem_post_internal(s_sem);

        /* 阻塞 500 ms：挂进延时链，由节拍唤醒 */
        arkrtos_task_wait_internal(500u);
    }
}

/**
* @brief 任务 B：等信号量，拿到就打印一次
* @details B 的 round 落后 A 一拍是正常的（A 先 post 再 sleep）。
*/
static void task_b(void)
{
    uint32 round = 0u;

    for(;;)
    {
        if(arkrtos_sem_wait_internal(s_sem, -1) == 0)
        {
            round++;
            s_b_rounds++;


            ARKRTOS_CONSOLE_PRINTF("[B] woke, round=%lu tick=%lu\n", (unsigned long)(round), (unsigned long)(arkrtos_kernel_get_tick()));
        }
    }
}

#if (ARKRTOS_USE_ARKVM == 1)
/**
* @brief 把 .arkvm 示例落进 ramfs（VFS 命名空间）
* @details QEMU 没有宿主文件注入通道，数组只是把文件送到板子上的手段；
*          `vm run /tmp/svc_demo.arkvm` 读的还是 VFS 里的这个文件。
*          写失败会打出来并停在这里：镜像里少了文件，后面 `vm run` 的报错
*          会指向「读不到」，把根因藏起来。
*/
static void task_fsvm(void)
{
    int32 rc;
    uint32 ok = 1u;

    rc = arkrtos_vfs_init();
    ARKRTOS_CONSOLE_PRINTF("[FS] vfs_init rc=%d\n", (int)rc);
    if(rc != 0)
    {
        ok = 0u;
    }

    if(ok != 0u)
    {
        rc = arkrtos_vfs_write_file("/tmp/hello.arkvm",
                                    (const uint8 *)ark_example_hello_arkvm,
                                    (uint32)ARK_EXAMPLE_HELLO_ARKVM_LEN);
        ARKRTOS_CONSOLE_PRINTF("[ARKVM] write hello rc=%d bytes=%lu\n",
                               (int)rc,
                               (unsigned long)(uint32)ARK_EXAMPLE_HELLO_ARKVM_LEN);
        if(rc != 0)
        {
            ok = 0u;
        }
    }

    if(ok != 0u)
    {
        rc = arkrtos_vfs_write_file("/tmp/svc_demo.arkvm",
                                    (const uint8 *)ark_example_svc_demo_arkvm,
                                    (uint32)ARK_EXAMPLE_SVC_DEMO_ARKVM_LEN);
        ARKRTOS_CONSOLE_PRINTF("[ARKVM] write svc_demo rc=%d bytes=%lu\n",
                               (int)rc,
                               (unsigned long)(uint32)ARK_EXAMPLE_SVC_DEMO_ARKVM_LEN);
        if(rc != 0)
        {
            ok = 0u;
        }
    }

#if (ARKVM_NO_LINUX != 1)
    if(ok != 0u)
    {
        rc = arkrtos_vfs_write_file("/tmp/lx_demo.arkvm",
                                    (const uint8 *)ark_example_lx_demo_arkvm,
                                    (uint32)ARK_EXAMPLE_LX_DEMO_ARKVM_LEN);
        ARKRTOS_CONSOLE_PRINTF("[ARKVM] write lx_demo rc=%d bytes=%lu\n",
                               (int)rc,
                               (unsigned long)(uint32)ARK_EXAMPLE_LX_DEMO_ARKVM_LEN);
        if(rc != 0)
        {
            ok = 0u;
        }
    }
#endif

    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}

/**
* @brief 开机自检：`vm info` + `vm run`，走的就是操作者敲的同一条命令路径
* @details 存在的意义是让「ark_vm 在 MCU 档上能跑」这件事有可复现的读数，
*          而不是只在 SoC 档证明过。`vm info` 会打出解释器来源版本与三个
*          容量（arena/image/stack）—— 门禁拿它与 Makefile 的容量旋钮对账。
*/
static void task_vmdemo(void)
{
    static char s_arg0[] = "vm";
    static char i_arg1[] = "info";
    static char *i_argv[] = { s_arg0, i_arg1 };
    static char s_arg1[] = "run";
    static char s_arg2[] = "/tmp/hello.arkvm";
    static char *s_argv[] = { s_arg0, s_arg1, s_arg2 };
    static char v_arg2[] = "/tmp/svc_demo.arkvm";
    static char *v_argv[] = { s_arg0, s_arg1, v_arg2 };
#if (ARKVM_NO_LINUX != 1)
    static char l_arg1[] = "run";
    static char l_arg2[] = "--linux";
    static char l_arg3[] = "/tmp/lx_demo.arkvm";
    static char *l_argv[] = { s_arg0, l_arg1, l_arg2, l_arg3 };
#endif

    /* 存储任务优先级比本任务高（13 < 14），阻塞 2 s 让它先把 blob 写完。
     * 真没写进去时 `vm run` 会自己报错，那行错误同样是证据。 */
    arkrtos_task_wait_internal(2000u);

    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] boot self-test: vm info\n");
    (void)arkrtos_arkvm_shell_cmd(2, i_argv);

    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] boot self-test: vm run /tmp/hello.arkvm\n");
    (void)arkrtos_arkvm_shell_cmd(3, s_argv);
    arkrtos_task_wait_internal(1000u);

#if (ARKVM_NO_LINUX != 1)
    /* 一次性退出的小例子先跑，槽位立刻空出来，后面 svc_demo 才拿得到。 */
    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] boot self-test: vm run --linux /tmp/lx_demo.arkvm\n");
    (void)arkrtos_arkvm_shell_cmd(4, l_argv);
    arkrtos_task_wait_internal(1000u);
#else
    /* 裁档构建里 --linux 必须被明确拒绝（而不是「读不到文件」）。这里故意
     * 真的发一次命令：拒装路径只有在被走过时才算验证过，光打一句注释不算。
     * 路径不必存在——适配层在解析路径之前就拦下了。 */
    static char t_arg2[] = "--linux";
    static char t_arg3[] = "/tmp/lx_demo.arkvm";
    static char *t_argv[] = { s_arg0, s_arg1, t_arg2, t_arg3 };

    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] linux personality trimmed (ARKVM_NO_LINUX=1),"
                           " expecting rejection:\n");
    (void)arkrtos_arkvm_shell_cmd(4, t_argv);
    arkrtos_task_wait_internal(200u);
#endif

    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] boot self-test: vm run /tmp/svc_demo.arkvm\n");
    (void)arkrtos_arkvm_shell_cmd(3, v_argv);

    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}
#endif /* ARKRTOS_USE_ARKVM */

/**
* @brief 进入空闲上下文并启动调度
* @details 顺序不可换：
*          1) enter_idle：把 sp 换到空闲栈（Cortex-M 上是切 PSP + CONTROL）；
*          2) start_timer：节拍开始走；
*          3) switch_enable：打开切换门闩并立刻置一次 PendSV，
*             第一个任务在这一步之后才开始运行；
*          4) 之后进入 WFI 循环。
*/
static void arkrtos_start_idle(void)
{
    uint32 sp = (uint32)(&s_idle_stack[IDLE_STACK_WORDS]);

    sp &= ~0x7u;      /* Cortex-M 要求 8 字节对齐（异常压栈时还会再对齐到 8） */

    #if (ARKRTOS_USE_STACK_GUARD == 1)
    /* 必须在 enter_idle 之前布防：这一刻 idle 栈还没被当作栈用，
     * 整段填图案是安全的；进入之后 main 的活帧就搬到这块栈上了。 */
    arkrtos_stack_guard_watch_context((uint32)(&s_idle_stack[0]),
                                      (uint32)sizeof(s_idle_stack), sp);
    #endif

    arkrtos_port_enter_idle(sp, 1u);

    arkrtos_port_start_timer(ARKRTOS_TICK_PERIOD_US);

    arkrtos_port_switch_enable();

    for(;;)
    {
        ARKRTOS_WFI();
    }
}

int main(void)
{
    int32 id_a;
    int32 id_b;
#if (ARKRTOS_USE_ARKVM == 1)
    int32 id_fsvm;
    int32 id_vmdemo;
    int32 id_shell;
#endif

    arkrtos_port_board_init();

    arkrtos_cfg_load();

    /* 任务先注册、再开中断：irq_init() 之后节拍随时可能来，
     * 那时任务表必须已经就位（顺序见 arkrtos_init.h 文件头 1~8 步）。 */
    id_a = arkrtos_task_register(task_a, s_stack_a, sizeof(s_stack_a), 10u, 0u);
    id_b = arkrtos_task_register(task_b, s_stack_b, sizeof(s_stack_b), 11u, 0u);
#if (ARKRTOS_USE_ARKVM == 1)
    /* 存储自检 13、VM 自检 14：都低于 A/B，读数不会被自检挤掉。 */
    id_fsvm = arkrtos_task_register(task_fsvm, s_stack_fsvm,
                                    sizeof(s_stack_fsvm), 13u, 0u);
    id_vmdemo = arkrtos_task_register(task_vmdemo, s_stack_vmdemo,
                                      sizeof(s_stack_vmdemo), 14u, 0u);
#endif

    arkrtos_port_irq_init();

    arkrtos_kernel_module_init();

    s_sem = arkrtos_sem_create_internal("mps2", 0);

    ARKRTOS_CONSOLE_PRINTF("\n[ark] mps2-an386 cortex-m4 bring-up\n[ark] task_a=%lu task_b=%lu sem=%lu sysclk=%lu tick_us=%lu\n", (unsigned long)((uint32)id_a), (unsigned long)((uint32)id_b), (unsigned long)((uint32)s_sem), (unsigned long)(arkrtos_port_get_system_clock()), (unsigned long)(ARKRTOS_TICK_PERIOD_US));

#if (ARKRTOS_USE_ARKVM == 1)
    /* Shell 是 `vm` 命令的命令面：注册它就等于把交互式控制台开起来。
     * 注册放在调度启动之前（与其它任务同一时点），注册失败要看得见。 */
    id_shell = arkrtos_shell_init();
    ARKRTOS_CONSOLE_PRINTF("[ark] arkvm: fsvm=%lu vmdemo=%lu shell=%lu\n",
                           (unsigned long)((uint32)id_fsvm),
                           (unsigned long)((uint32)id_vmdemo),
                           (unsigned long)((uint32)id_shell));
#endif

    arkrtos_start_idle();

    return 0;
}
