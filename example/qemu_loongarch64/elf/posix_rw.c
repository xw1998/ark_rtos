/**
* @file posix_rw.c
* @brief R-20：POSIX 读写锁并发夹具（QEMU LoongArch64，PLV3 App）
* @details 这文件补的是一条**语义**欠账，不是新功能：
*          `pthread_rwlock_*` 在板上只跑过单任务状态机（trylock 叠加—放掉
*          —写者拒绝—destroy），从来没有两个读者真正同时在锁里，也没有
*          「写者排着队、读者不停到达」这种负载。「多读者重叠」与「写者
*          不饿死」正是读写锁最容易写错的两条语义，而单任务状态机对它们
*          是哑的。
*
*          为什么必须做成 App（PLV3）而不是内核任务：POSIX 层跑在用户侧，
*          它每一条同步原语都是一次 SVC。内核态不能用用户窗口里的参数块，
*          也拿不到「调用者自己的代码/内存窗口」——`pthread_create` 要的
*          正是这两样。所以夹具走真实的装载路径：写进 ramfs、exec、降权
*          任务，和普通 App 完全一样。
*
*          演示形状（三个 pthread + 主线程当检查者）：
*            * reader x2：拿读锁 → 记「锁里现在有几个读者」→ 持锁 3 ms
*              （制造重叠窗口）→ 放锁；`in_readers >= 2` 即一次重叠命中。
*            * writer：循环 20 轮，每轮拿写锁、核对写锁期间读者数为 0、
*              放锁后停 5 ms 再来。20 轮之间读者持续到达。
*            * checker（主线程）：join 三个线程后打读数。
*
*          判据（同时成立才算过，由 tools/posix_rwlock_gate.py 判）：
*            overlap_hits >= 1            两个读者真的同时在锁里
*            writer rounds == 20          写者每轮都拿到了写锁
*            violations == 0              持写锁时读者数必须为 0
*            lock_rc == 0                 没有一次加/解锁返回错误
*            max_wait_ms <= 50            读者持续到达下写者仍有限等待
*
*          为什么 max_wait_ms 能钉住「写者优先」：实现里读者在
*          `wait_writers > 0` 时也排队；如果把这条门槛删掉，读者会在 5 ms
*          的写者间隙里插队，写者的等待随轮数线性增长直到超界（本文件
*          `docs/同步原语与令牌守恒.md` §5 记了这条反假绿推理）。
*
*          计数用一把 POSIX 互斥量保护，不用「volatile 自增」：这是多任务
*          真负载，非原子的 ++ 会把重叠窗口本身读歪。
*
* @note 默认不进任何构建。只在 `USE_POSIX=1` 下编出 posix_rw.elf，由
*       elf_demo 写进 ramfs 再 exec；默认档镜像与改动前逐字节一致。
* @author xw
*/

#include "pthread.h"

#define RWDEMO_WRITER_ROUNDS    20
#define RWDEMO_READ_HOLD_MS     3u
#define RWDEMO_WRITER_GAP_MS    5u
#define RWDEMO_WAIT_LIMIT_MS    50u   /* 与门禁判据同一个数，改这里要改那边 */
#define RWDEMO_READER_PRIO      10u
#define RWDEMO_WRITER_PRIO      10u
#define RWDEMO_STACK_BYTES      (1024u * 4u)

/* ---- 系统调用：只用到控制台写与退出码两条 ----
 * 与 hello.c 同一套约定：a0 = 参数块指针；参数块是 32 位字（本板窗口
 * VA = 0x02000000，截到 32 位不丢信息）。 */
#define ARK_SVC_DEV_IO          0x10u
#define ARK_SVC_THREAD_CTRL     0x1Bu

#define ARK_DEV_SUB_OPEN        1u
#define ARK_DEV_SUB_WRITE       3u
#define ARK_THREAD_SUB_EXIT_CODE 4u

typedef unsigned int ark_arg;

static int ark_svc(unsigned long num, ark_arg *params)
{
    register unsigned long a0 __asm__("a0") = (unsigned long)params;

    switch (num)
    {
        case ARK_SVC_DEV_IO:
            __asm__ volatile("syscall 0x10" : "+r"(a0) : : "memory");
            break;
        default:
            __asm__ volatile("syscall 0x1B" : "+r"(a0) : : "memory");
            break;
    }
    return (int)a0;
}

static int g_console = -1;

static unsigned long str_len(const char *s)
{
    unsigned long n = 0ul;

    while (s[n] != '\0')
    {
        n++;
    }
    return n;
}

static void out(const char *s)
{
    ark_arg params[4];

    if ((g_console < 0) || (s == 0))
    {
        return;
    }
    params[0] = ARK_DEV_SUB_WRITE;
    params[1] = (ark_arg)g_console;
    params[2] = (ark_arg)(unsigned long)s;
    params[3] = (ark_arg)str_len(s);
    (void)ark_svc(ARK_SVC_DEV_IO, params);
}

static void out_num(long v)
{
    char buf[24];
    int  i = 0;
    unsigned long u;

    if (v < 0)
    {
        out("-");
        u = (unsigned long)(-v);
    }
    else
    {
        u = (unsigned long)v;
    }
    if (u == 0ul)
    {
        out("0");
        return;
    }
    while ((u != 0ul) && (i < (int)(sizeof(buf) - 1)))
    {
        buf[i] = (char)('0' + (int)(u % 10ul));
        u /= 10ul;
        i++;
    }
    while (i > 0)
    {
        char one[2];

        i--;
        one[0] = buf[i];
        one[1] = '\0';
        out(one);
    }
}

static void open_console(void)
{
    ark_arg params[4];
    static char dev_name[] = "ttyS0";   /* 必须是 RAM 里的名字，字面量在只读段 */

    params[0] = ARK_DEV_SUB_OPEN;
    params[1] = (ark_arg)(unsigned long)dev_name;
    params[2] = 0u;
    params[3] = 0u;
    g_console = ark_svc(ARK_SVC_DEV_IO, params);
}

/* ---- 被测对象与读数 ---- */
static pthread_rwlock_t s_rw;
static pthread_mutex_t  s_cnt = PTHREAD_MUTEX_INITIALIZER;
static volatile int32   s_stop;
static volatile int32   s_in_readers;
static volatile int32   s_overlap_hits;
static volatile int32   s_read_rounds;
static volatile int32   s_writer_rounds;
static volatile int32   s_violations;
static volatile int32   s_max_wait_ms;
static volatile int32   s_lock_rc;

extern uint32 arkrtos_get_time_ms(void);
extern void   arkrtos_task_wait(uint32 ms);

static void cnt_add(volatile int32 *p, int32 delta)
{
    (void)pthread_mutex_lock(&s_cnt);
    *p += delta;
    (void)pthread_mutex_unlock(&s_cnt);
}

static void *rw_reader(void *arg)
{
    (void)arg;

    while (s_stop == 0)
    {
        if (pthread_rwlock_rdlock(&s_rw) != 0)
        {
            cnt_add(&s_lock_rc, 1);
            break;
        }

        (void)pthread_mutex_lock(&s_cnt);
        s_in_readers++;
        if (s_in_readers >= 2)
        {
            s_overlap_hits++;
        }
        (void)pthread_mutex_unlock(&s_cnt);

        /* 持读锁停一小段：另一个读者必须在这段窗口里也能进来，否则
         * 「多读者共存」这条语义在真实调度下就没被走到。 */
        arkrtos_task_wait(RWDEMO_READ_HOLD_MS);

        (void)pthread_mutex_lock(&s_cnt);
        s_in_readers--;
        (void)pthread_mutex_unlock(&s_cnt);

        if (pthread_rwlock_unlock(&s_rw) != 0)
        {
            cnt_add(&s_lock_rc, 1);
            break;
        }
        cnt_add(&s_read_rounds, 1);
    }
    return 0;
}

static void *rw_writer(void *arg)
{
    int32 r;

    (void)arg;
    for (r = 0; r < RWDEMO_WRITER_ROUNDS; r++)
    {
        uint32 t0 = arkrtos_get_time_ms();
        uint32 dt;
        int32  readers_inside;

        if (pthread_rwlock_wrlock(&s_rw) != 0)
        {
            cnt_add(&s_lock_rc, 1);
            break;
        }

        dt = arkrtos_get_time_ms() - t0;
        (void)pthread_mutex_lock(&s_cnt);
        readers_inside = s_in_readers;
        if (dt > (uint32)s_max_wait_ms)
        {
            s_max_wait_ms = (int32)dt;
        }
        if (readers_inside != 0)
        {
            s_violations++;
        }
        s_writer_rounds++;
        (void)pthread_mutex_unlock(&s_cnt);

        if (pthread_rwlock_unlock(&s_rw) != 0)
        {
            cnt_add(&s_lock_rc, 1);
            break;
        }

        /* 这 5 ms 的空档是给读者的「持续到达」：写者优先如果写错，读者
         * 会在这里抢在前面，下一轮写者的等待就会一路抬上去。 */
        arkrtos_task_wait(RWDEMO_WRITER_GAP_MS);
    }

    s_stop = 1;
    return 0;
}

static int spawn(pthread_t *t, void *(*fn)(void *))
{
    pthread_attr_t attr;

    (void)pthread_attr_init(&attr);
    attr.stackaddr = 0;
    attr.stacksize = RWDEMO_STACK_BYTES;
    attr.priority  = RWDEMO_READER_PRIO;
    attr.period_ms = 0u;
    return pthread_create(t, &attr, fn, 0);
}

static void app_main(void)
{
    pthread_t t_r1;
    pthread_t t_r2;
    pthread_t t_w;
    int init_rc;
    int destroy_rc;

    open_console();
    out("[posixrw] entry\n");

    init_rc = pthread_rwlock_init(&s_rw, 0);
    out("[posixrw] init rc=");
    out_num(init_rc);
    out((init_rc == 0) ? " ok\n" : " FAILED\n");

    if (init_rc == 0)
    {
        if ((spawn(&t_r1, rw_reader) == 0) &&
            (spawn(&t_r2, rw_reader) == 0) &&
            (spawn(&t_w, rw_writer) == 0))
        {
            (void)pthread_join(t_r1, 0);
            (void)pthread_join(t_r2, 0);
            (void)pthread_join(t_w, 0);

            out("[posixrw] readers read_rounds=");
            out_num(s_read_rounds);
            out(" overlap_hits=");
            out_num(s_overlap_hits);
            out("\n");
            out("[posixrw] writer rounds=");
            out_num(s_writer_rounds);
            out(" max_wait_ms=");
            out_num(s_max_wait_ms);
            out(" violations=");
            out_num(s_violations);
            out(" lock_rc=");
            out_num(s_lock_rc);
            out("\n");
        }
        else
        {
            out("[posixrw] thread create FAILED\n");
            s_stop = 1;
        }

        destroy_rc = pthread_rwlock_destroy(&s_rw);
        out("[posixrw] done destroy_rc=");
        out_num(destroy_rc);
        out("\n");
    }
}

/* 入口：sp 由内核按 Linux 布局铺好；这里不读它，但要先有汇编垫片才能
 * 安全进 C（理由见 hello.c）。 */
void posix_rw_main(unsigned long sp);

__asm__(
    ".section .text._start,\"ax\"\n"
    ".globl _start\n"
    ".type  _start, @function\n"
    "_start:\n"
    "  move $a0, $sp\n"
    "  bl   posix_rw_main\n"
    "1:\n"
    "  b    1b\n"
    ".size  _start, .-_start\n"
    ".previous\n"
);

void posix_rw_main(unsigned long sp)
{
    ark_arg params[4];

    (void)sp;
    app_main();

    /* 带退出码结束自己：shell/elf_demo 的 exec 等着这个码。 */
    params[0] = ARK_THREAD_SUB_EXIT_CODE;
    params[1] = 0u;
    params[2] = 0u;
    params[3] = 0u;
    (void)ark_svc(ARK_SVC_THREAD_CTRL, params);
    for (;;)
    {
    }
}
