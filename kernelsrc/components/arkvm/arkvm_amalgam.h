/* ---------------------------------------------------------------------------
 * ark_vm core 单文件合并产物 —— 由 tools/amalgamate.py 生成，请勿手工编辑。
 * 源码真源在 ark_vm 仓库的 core/ 与 include/，改那边，然后重跑：
 *     python tools/amalgamate.py
 * 门禁会跑 --check，产物与源码不同步即红。
 * ------------------------------------------------------------------------- */

#ifndef ARKVM_AMALGAM_H
#define ARKVM_AMALGAM_H

#include <stdint.h>
#include <stddef.h>

/* ===== include/arkvm_abi.h ===== */
/**
* @file arkvm_abi.h
* @brief ark_vm guest 系统调用 ABI：唯一真源（core / port / SDK 三侧共用）
* @details 冻结口径
*
*          调用约定（ilp32）：
*              a7 = 服务号（arkvm_sys_t）
*              a6 = 子命令号（同一服务的不同操作；目前 0）
*              a0..a5 = 参数（指针是 guest 虚拟地址）
*              返回：a0 = 0 或负 errno（Linux 号段，见下），a1 = 附加输出
*
*          为什么是 a6/a7 而不是 a0 做子命令：a0..a5 六个参数槽一个都不能少
*          （write 就要 fd/ptr/len 三个，fs 类要五个），子命令必须另占一个寄存器。
*
*          版本纪律：号只增不改。给一个号换了语义 = ABI 破坏，
*          已装机的应用二进制会在新内核上"调通但做错事"。
*
* @note 本文件不依赖任何头文件，SDK 侧用 -nostdinc 也能编。
* @author xw
*/
#ifndef ARKVM_ABI_H
#define ARKVM_ABI_H

/** @brief ABI 版本，写进 .arkvm 映像头；装载器拒绝高于自身的版本 */
#define ARKVM_ABI_VERSION       1u

/* ---------------------------------------------------------------- 寄存器约定 */

#define ARKVM_REG_ZERO          0u
#define ARKVM_REG_SP            2u
#define ARKVM_REG_A0            10u
#define ARKVM_REG_A1            11u
#define ARKVM_REG_A6            16u   /* 子命令 */
#define ARKVM_REG_A7            17u   /* 服务号 */

/* ---------------------------------------------------------------- 服务号 */

/** @brief 退出：a0 = 退出码（低 8 位），不返回 */
#define ARKVM_SYS_EXIT          0x00u
/** @brief 写：a0 = fd（1=stdout, 2=stderr），a1 = buf, a2 = len；返回写入字节数 */
#define ARKVM_SYS_WRITE         0x01u
/** @brief 读：a0 = fd（0=stdin），a1 = buf, a2 = len；返回读到字节数 */
#define ARKVM_SYS_READ          0x02u
/** @brief 堆增长：a0 = 有符号增量；返回旧 break（失败 -ENOMEM） */
#define ARKVM_SYS_SBRK          0x03u
/** @brief 单调时钟：返回微秒，a0/a1 拼 64 位（低/高） */
#define ARKVM_SYS_CLOCK_US      0x04u
/** @brief 睡眠：a0 = 微秒；宿主可真阻塞；返回 0 */
#define ARKVM_SYS_SLEEP_US      0x05u
/** @brief 让出：返回 0 */
#define ARKVM_SYS_YIELD         0x06u
/** @brief 日志：a0 = level, a1 = tag(字符串指针), a2 = msg(字符串指针) */
#define ARKVM_SYS_LOG           0x07u
/** @brief 虚拟机信息：a0 = 输出缓冲指针, a1 = 缓冲长度；返回结构体字节数 */
#define ARKVM_SYS_VMINFO        0x08u

/** @brief 宿主自定义段起点：0x10 起的服务号由 port 解释，core 只做指针校验与转发 */
#define ARKVM_SYS_HOST_BASE     0x10u
/** @brief 宿主自定义段终点（含） */
#define ARKVM_SYS_HOST_LAST     0x3Fu

/* ---------------------------------------------------------------- 日志等级 */

#define ARKVM_LOG_ERROR         0u
#define ARKVM_LOG_WARN          1u
#define ARKVM_LOG_INFO          2u
#define ARKVM_LOG_DEBUG         3u

/* ---------------------------------------------------------------- errno（Linux 号段） */

#define ARKVM_EPERM             (-1)
#define ARKVM_ENOENT            (-2)
#define ARKVM_EIO               (-5)
#define ARKVM_EBADF             (-9)
#define ARKVM_ENOMEM            (-12)
#define ARKVM_EFAULT            (-14)
#define ARKVM_EINVAL            (-22)
#define ARKVM_ERANGE            (-34)
#define ARKVM_ENOSYS            (-38)

/* M3 服务集用到的追加号段（与 Linux 通用 errno 对齐，便于 port 直传内核值） */
#define ARKVM_EAGAIN            (-11)   /**< 现在拿不到，稍后重试（core 自动退 pc 重试） */
#define ARKVM_EBUSY             (-16)   /**< 被占用（trylock 失败 / 有等待者） */
#define ARKVM_EEXIST            (-17)   /**< 已存在 */
#define ARKVM_ENOTDIR           (-20)   /**< 不是目录 */
#define ARKVM_EISDIR            (-21)   /**< 是目录 */
#define ARKVM_ENOSPC            (-28)   /**< 空间不足 */
#define ARKVM_EROFS             (-30)   /**< 只读文件系统（写被拒） */
#define ARKVM_EDEADLK           (-35)   /**< 自己等自己 */
#define ARKVM_ENAMETOOLONG      (-36)   /**< 名字太长 */
#define ARKVM_ENOTEMPTY         (-39)   /**< 目录非空 */
#define ARKVM_ENOTSOCK          (-88)   /**< 不是套接字 */
#define ARKVM_EOPNOTSUPP        (-95)   /**< 操作不支持 */
#define ARKVM_EAFNOSUPPORT      (-97)   /**< 地址族不支持 */
#define ARKVM_ENOTCONN          (-107)  /**< 未连接 */
#define ARKVM_ETIMEDOUT         (-110)  /**< 超时 */
#define ARKVM_ECONNREFUSED      (-111)  /**< 连接被拒 */

/* ---------------------------------------------------------------- vminfo */

/** @brief 'A''V''R''M' 小端 */
#define ARKVM_VMINFO_MAGIC      0x4D525641u

/** @brief 架构标记（同时用于 .arkvm 映像头的 arch 字段） */
#define ARKVM_ARCH_RV32I        1u
#define ARKVM_ARCH_RV32IM       2u

/** @brief 能力位（vminfo.flags） */
#define ARKVM_CAP_M            (1u << 0)   /**< 支持 M 扩展 */
#define ARKVM_CAP_WX_STRICT    (1u << 1)   /**< 取指限定在可执行段 */
#define ARKVM_CAP_MISALIGNED   (1u << 2)   /**< 支持非对齐访存 */
#define ARKVM_CAP_TRACE        (1u << 3)   /**< 支持指令轨迹 */

/**
* @brief 传给 guest 的只读信息块（ARKVM_SYS_VMINFO）
* @note 全部小端、自然对齐；新增字段只能追加在 name 之后，
*       且用 abi 版本号区分——guest 按 a1 传入自己的缓冲长度，短了就只写前缀。
*/
typedef struct arkvm_vminfo {
    unsigned int  magic;
    unsigned int  abi;          /**< ARKVM_ABI_VERSION */
    unsigned int  arch;         /**< ARKVM_ARCH_* */
    unsigned int  flags;        /**< ARKVM_CAP_* */
    unsigned int  arena_size;
    unsigned int  image_size;
    unsigned int  stack_size;
    unsigned int  insn_count;
    char          name[24];
} arkvm_vminfo_t;

#endif /* ARKVM_ABI_H */

/* ===== include/arkvm_svc.h ===== */
/**
* @file arkvm_svc.h
* @brief ark_vm 系统服务 ABI（M3）：event / sync / mq / timer / mempool / fs / net
* @details 与 arkvm_abi.h 同一套调用约定（a7 服务号、a6 子命令、a0..a5 参数、
*          a0 返回 0 或负 errno、a1 附加输出），本文件只把"宿主段"的号段
*          切成标准服务与厂商自定义两块，并把每个服务的子命令与参数冻结。
*
*          号段划分（0x10..0x3F 仍是"core 原样转发给 port"的那一段）：
*              0x10..0x1F  标准系统服务（event/sync/mq/timer/mempool）
*              0x20..0x2F  标准服务扩展（fs 占 0x20）
*              0x30        网络（单号，占用厂商段首号）
*              0x31..0x3D  厂商自定义
*              0x3E        厂商 ping（保留演示位）
*              0x3F        厂商最大号
*
*          标准服务号 = 0x10..0x2F 与 0x30；其余 0x31..0x3F 由 port/厂商定义，
*          core 只做原样转发，不认识其中任何子命令。
*
*          冻结纪律（与 0x00..0x08 同）：号只增不改；子命令只增不改；
*          参数位置只增不改（新增参数只能追加在 a5 之后，即换新子命令）。
*
*          句柄是无符号不透明整数（内部是「代数 | 下标」），0 永远非法——
*          这样"忘了判断失败"的 guest 拿 0 去用会拿到 -EINVAL，而不是操作到
*          别人刚销毁又重建出来的对象上。
*
*          阻塞约定：返回 -ARKVM_EAGAIN 表示"现在拿不到，稍后重试"。
*          core 看到 -EAGAIN 会把 pc 退回 ecall 并让出一次，guest 无需自己重试；
*          带 timeout 的接口超时后返回 -ARKVM_ETIMEDOUT，不会永远 -EAGAIN。
*
* @note 本文件不依赖任何头文件，可与 arkvm_abi.h 一起在 -nostdinc 下编译。
* @author xw
*/
#ifndef ARKVM_SVC_H
#define ARKVM_SVC_H

/* ---------------------------------------------------------------- 服务号 */

/** @brief 事件组（位掩码） */
#define ARKVM_SYS_EVENT         0x10u
/** @brief 同步原语（信号量 / 互斥量 / 条件变量） */
#define ARKVM_SYS_SYNC          0x11u
/** @brief 消息队列 */
#define ARKVM_SYS_MQ            0x12u
/** @brief 定时器 */
#define ARKVM_SYS_TIMER         0x13u
/** @brief 定长内存池 */
#define ARKVM_SYS_MEMPOOL       0x14u
/** @brief 文件系统 */
#define ARKVM_SYS_FS            0x20u
/** @brief 网络 */
#define ARKVM_SYS_NET           0x30u
/** @brief 厂商 ping（保留演示位） */
#define ARKVM_SYS_VENDOR_PING   0x3Eu

/** @brief 标准服务号上界（含）：0x10..0x2F 由本文件定义 */
#define ARKVM_SYS_STD_LAST      0x2Fu

/* 追加的 errno 统一放在 arkvm_abi.h（唯一真源），本文件不再重复定义。 */

/* ---------------------------------------------------------------- 通用标志与句柄 */

/** @brief 句柄 0 非法 */
#define ARKVM_HANDLE_NONE       0u
/** @brief 句柄下标位宽：低 8 位是槽位，高 24 位是代数 */
#define ARKVM_HANDLE_INDEX_MASK 0xFFu
/** @brief 从句柄取槽位 */
#define ARKVM_HANDLE_INDEX(h)   ((h) & ARKVM_HANDLE_INDEX_MASK)
/** @brief 从句柄取代数 */
#define ARKVM_HANDLE_GEN(h)     ((h) >> 8)

/** @brief 超时：无限等待 */
#define ARKVM_TIMEOUT_FOREVER   0xFFFFFFFFu
/** @brief 超时：不等待（只试一次） */
#define ARKVM_TIMEOUT_NONE      0u

/* ---------------------------------------------------------------- event（0x10） */

#define ARKVM_EVENT_CREATE      0u   /**< a0 = flags，见下；返回句柄 */
#define ARKVM_EVENT_DESTROY     1u   /**< a0 = 句柄；返回 0 */
#define ARKVM_EVENT_SET         2u   /**< a0 = 句柄, a1 = bits；返回 0 */
#define ARKVM_EVENT_CLEAR       3u   /**< a0 = 句柄, a1 = bits；返回 0 */
#define ARKVM_EVENT_WAIT        4u   /**< a0 = 句柄, a1 = bits, a2 = mode, a3 = timeout_us
                                         返回 a0=0，a1 = 等待前的位图 */
#define ARKVM_EVENT_GET         5u   /**< a0 = 句柄；返回 a0=0，a1 = 当前位图 */

/** @brief EVENT_CREATE flags：bit0 = 1 → 关掉"等成功后自动清位" */
#define ARKVM_EVENT_F_MANUAL_CLEAR  1u

/** @brief EVENT_WAIT mode：任意一位 / 全部位 */
#define ARKVM_EVENT_ANY         0u
#define ARKVM_EVENT_ALL         1u

/* ---------------------------------------------------------------- sync（0x11） */

#define ARKVM_SYNC_SEM_CREATE   0u   /**< a0 = 初值, a1 = 上限（0 = 不限）；返回句柄 */
#define ARKVM_SYNC_SEM_WAIT     1u   /**< a0 = 句柄, a1 = timeout_us；返回 0 */
#define ARKVM_SYNC_SEM_POST     2u   /**< a0 = 句柄；返回 a1 = post 后计数 */
#define ARKVM_SYNC_SEM_GET      3u   /**< a0 = 句柄；返回 a1 = 当前计数 */
#define ARKVM_SYNC_MUTEX_CREATE 4u   /**< 无参；返回句柄 */
#define ARKVM_SYNC_MUTEX_LOCK   5u   /**< a0 = 句柄, a1 = timeout_us；返回 0 */
#define ARKVM_SYNC_MUTEX_UNLOCK 6u   /**< a0 = 句柄；返回 0（非持有者 -EPERM） */
#define ARKVM_SYNC_MUTEX_TRYLOCK 7u  /**< a0 = 句柄；返回 0 或 -EBUSY */
#define ARKVM_SYNC_COND_CREATE  8u   /**< 无参；返回句柄 */
#define ARKVM_SYNC_COND_WAIT    9u   /**< a0 = 条件句柄, a1 = 互斥句柄, a2 = timeout_us */
#define ARKVM_SYNC_COND_SIGNAL  10u  /**< a0 = 条件句柄；唤醒一个 */
#define ARKVM_SYNC_COND_BCAST   11u  /**< a0 = 条件句柄；唤醒全部 */
#define ARKVM_SYNC_DESTROY      12u  /**< a0 = 句柄；返回 0（有等待者 -EBUSY） */

/* ---------------------------------------------------------------- mq（0x12） */

#define ARKVM_MQ_CREATE         0u   /**< a0 = 条目数, a1 = 每条字节数；返回句柄 */
#define ARKVM_MQ_SEND           1u   /**< a0 = 句柄, a1 = 数据指针, a2 = timeout_us */
#define ARKVM_MQ_RECV           2u   /**< a0 = 句柄, a1 = 缓冲指针, a2 = timeout_us */
#define ARKVM_MQ_COUNT          3u   /**< a0 = 句柄；返回 a1 = 当前条目数 */
#define ARKVM_MQ_DESTROY        4u   /**< a0 = 句柄；返回 0（非空 -EBUSY） */

/* ---------------------------------------------------------------- timer（0x13） */

#define ARKVM_TIMER_CREATE      0u   /**< a0 = 周期 us, a1 = 自动重装(0/1)；返回句柄 */
#define ARKVM_TIMER_START       1u   /**< a0 = 句柄；返回 0 */
#define ARKVM_TIMER_STOP        2u   /**< a0 = 句柄；返回 a1 = 剩余 us */
#define ARKVM_TIMER_WAIT        3u   /**< a0 = 句柄, a1 = timeout_us；到期返回 0 */
#define ARKVM_TIMER_DESTROY     4u   /**< a0 = 句柄；返回 0 */

/* ---------------------------------------------------------------- mempool（0x14） */

#define ARKVM_MEMPOOL_CREATE    0u   /**< a0 = 区域 VA, a1 = 字节数, a2 = 块大小；返回句柄 */
#define ARKVM_MEMPOOL_ALLOC     1u   /**< a0 = 句柄；返回 a1 = 块 VA（0 = 无空闲） */
#define ARKVM_MEMPOOL_FREE      2u   /**< a0 = 句柄, a1 = 块 VA；返回 0 */
#define ARKVM_MEMPOOL_STAT      3u   /**< a0 = 句柄；返回 a1 = 空闲块数(低 16 位) | 总块数(高 16 位) */
#define ARKVM_MEMPOOL_DESTROY   4u   /**< a0 = 句柄；返回 0（有未归还块 -EBUSY） */

/* ---------------------------------------------------------------- fs（0x20） */

/** @brief open：a0 = 路径 VA, a1 = 标志（ARKVM_O_*）, a2 = 权限位；返回 fd */
#define ARKVM_FS_OPEN           0u
/** @brief read：a0 = fd, a1 = 缓冲 VA, a2 = 长度；返回读到字节数 */
#define ARKVM_FS_READ           1u
/** @brief write：a0 = fd, a1 = 缓冲 VA, a2 = 长度；返回写入字节数 */
#define ARKVM_FS_WRITE          2u
/** @brief close：a0 = fd；返回 0 */
#define ARKVM_FS_CLOSE          3u
/** @brief seek：a0 = fd, a1 = 偏移（有符号）, a2 = whence；返回 a1 = 新位置 */
#define ARKVM_FS_SEEK           4u
/** @brief stat：a0 = 路径 VA, a1 = 输出结构 VA；返回 0 */
#define ARKVM_FS_STAT           5u
/** @brief unlink：a0 = 路径 VA；返回 0 */
#define ARKVM_FS_UNLINK         6u
/** @brief mkdir：a0 = 路径 VA；返回 0 */
#define ARKVM_FS_MKDIR          7u
/** @brief getcwd：a0 = 缓冲 VA, a1 = 缓冲长度；返回写入字节数（含结尾 0）
 *  @note 宿主未提供时回 -ENOSYS，调用方可以自己给一个默认路径。 */
#define ARKVM_FS_GETCWD         8u
/** @brief fstat：a0 = fd, a1 = 输出结构 VA（arkvm_stat_t）；返回 0
 *  @note fd 语义与 open 返回值一致（宿主 fd 由中枢表映射，不直传）。 */
#define ARKVM_FS_FSTAT          9u
/** @brief rmdir：a0 = 路径 VA；返回 0
 *  @note 与 MKDIR 成对：UNLINK 只删文件，目录必须走这里。宿主未提供时回 -ENOSYS。 */
#define ARKVM_FS_RMDIR          10u
/** @brief rename：a0 = 源路径 VA, a1 = 目标路径 VA；返回 0
 *  @note 0.3.3 追加。语义按 POSIX rename()：同目录改名/覆盖普通文件；跨设备不支持。
 *        宿主未提供回调时回 -ENOSYS。 */
#define ARKVM_FS_RENAME         11u

/** @brief 打开标志（与 POSIX 值一致，便于 port 直传） */
#define ARKVM_O_RDONLY          0x0000u
#define ARKVM_O_WRONLY          0x0001u
#define ARKVM_O_RDWR            0x0002u
#define ARKVM_O_CREAT           0x0040u
#define ARKVM_O_EXCL            0x0080u
#define ARKVM_O_TRUNC           0x0200u
#define ARKVM_O_APPEND          0x0400u

/** @brief 路径最大长度（不含结尾 0）；超长返回 -ENAMETOOLONG */
#define ARKVM_PATH_MAX          96u

/** @brief whence */
#define ARKVM_SEEK_SET          0u
#define ARKVM_SEEK_CUR          1u
#define ARKVM_SEEK_END          2u

/**
* @brief FS_STAT 输出结构（32 字节，全部小端、自然对齐）
* @note guest 侧缓冲按 a1 长度截断写：短缓冲只拿到前缀，不会踩到缓冲外。
*/
typedef struct arkvm_stat {
    unsigned int  mode;      /**< bit0=1 目录，bit1=1 只读，其余保留 */
    unsigned int  size;      /**< 字节数（目录为 0） */
    unsigned int  mtime;     /**< 秒（可 0） */
    unsigned int  reserved;
} arkvm_stat_t;

/** @brief stat.mode 位 */
#define ARKVM_STAT_DIR          0x0001u
#define ARKVM_STAT_RDONLY       0x0002u

/* ---------------------------------------------------------------- net（0x30） */

/** @brief socket：a0 = 域, a1 = 类型, a2 = 协议；返回 fd */
#define ARKVM_NET_SOCKET        0u
/** @brief connect：a0 = fd, a1 = 地址 VA；返回 0 */
#define ARKVM_NET_CONNECT       1u
/** @brief send：a0 = fd, a1 = 缓冲 VA, a2 = 长度, a3 = 标志；返回发送字节数 */
#define ARKVM_NET_SEND          2u
/** @brief recv：a0 = fd, a1 = 缓冲 VA, a2 = 长度, a3 = 标志；返回收到字节数 */
#define ARKVM_NET_RECV          3u
/** @brief close：a0 = fd；返回 0 */
#define ARKVM_NET_CLOSE         4u
/** @brief listen：a0 = fd, a1 = backlog；返回 0 */
#define ARKVM_NET_LISTEN        5u
/** @brief accept：a0 = fd, a1 = 对端地址输出 VA（可 0）；返回新 fd */
#define ARKVM_NET_ACCEPT        6u
/** @brief bind：a0 = fd, a1 = 地址 VA；返回 0 */
#define ARKVM_NET_BIND          7u

#define ARKVM_AF_INET           2u      /**< IPv4（M3 唯一支持的域） */
#define ARKVM_SOCK_STREAM       1u
#define ARKVM_SOCK_DGRAM        2u

/**
* @brief 网络地址（8 字节）：family + 端口 + IPv4 地址（网络字节序）
* @note 只支持 IPv4：M3 不做 IPv6/Unix 域；不支持时返回 -EAFNOSUPPORT。
*/
typedef struct arkvm_sockaddr {
    unsigned short family;
    unsigned short port;     /**< 主机字节序 */
    unsigned char  addr[4];  /**< IPv4，网络字节序 */
    unsigned char  pad[0];
} arkvm_sockaddr_t;

/**
* @brief 设备信息（预留：M3 只用 stat 结构，设备号查询走 vminfo）
* @note 保留定义以免后续追加时改结构布局。
*/
typedef struct arkvm_devinfo {
    unsigned int  dev;
    unsigned int  size;
} arkvm_devinfo_t;

#endif /* ARKVM_SVC_H */

/* ===== core/arkvm.h ===== */
/**
* @file arkvm.h
* @brief ark_vm core 公共接口：实例、端口、装载、执行、陷阱
* @details core 是纯 C99：不 include 任何 libc 头（除 <stdint.h>/<stddef.h> 的类型），
*          不做 malloc，不 printf，不依赖宿主字节序（只接受小端宿主，配置期由
*          ARKVM_HOST_BIG_ENDIAN 检测拒绝）。
*
*          典型用法：
*              static arkvm_vm vm;                              // 静态分配，无 malloc
*              static unsigned char arena[64 * 1024];
*              arkvm_init(&vm, &port, ctx, arena, sizeof arena);
*              arkvm_load_elf(&vm, elf, elf_len, &boot);
*              while (arkvm_run(&vm, 4096) == ARKVM_OK) { ... }  // 每片 4096 条
*
* @author xw
*/
#ifndef ARKVM_H
#define ARKVM_H


#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- 基本类型 */

typedef uint8_t  arkvm_u8;
typedef int8_t   arkvm_i8;
typedef uint16_t arkvm_u16;
typedef int16_t  arkvm_i16;
typedef uint32_t arkvm_u32;
typedef int32_t  arkvm_i32;
typedef uint64_t arkvm_u64;
typedef int64_t  arkvm_i64;
/** @brief 宿主侧字宽：= 指针宽度（port 的 svc 参数用它，避免 64 位宿主截断指针） */
typedef uintptr_t arkvm_word_t;

/**
* @brief 分块读源：把映像的 [off, off+len) 读进 dst
* @details 流式装载（arkvm_load_elf_stream）用的就是它。约束：
*          - 只允许在 **装载期** 调用；返回 0 = 成功，非 0 = 失败（短读/越界/IO 错）；
*          - core 一次最多要 64 B（判据 S2），实现里别假设 len 很大；
*          - off 是**映像内偏移**（不是文件偏移），用容器时由调用方加上 elf_off。
*          这样 MCU 上不必为映像预留整块 RAM：给一个读窗口就能装大映像。
*/
typedef int (*arkvm_read_fn)(void *ctx, arkvm_u32 off, void *dst, arkvm_u32 len);

/* ---------------------------------------------------------------- 返回值 */

/** @brief 一片跑完、仍有预算（继续调用 arkvm_run 即可） */
#define ARKVM_OK        0
/** @brief guest 调了 exit（退出码在 vm->exit_code） */
#define ARKVM_EXIT      1
/** @brief guest 触发陷阱（详情在 vm->fault）；实例不可继续运行 */
#define ARKVM_TRAP      2
/** @brief 参数/状态错误（宿主用法错，不是 guest 错） */
#define ARKVM_ERR       (-1)

/* ---------------------------------------------------------------- 陷阱码 */

enum arkvm_fault_code {
    ARKVM_FAULT_NONE = 0,
    ARKVM_FAULT_ILLEGAL = 1,             /**< 未知 opcode / 非法 funct 组合 */
    ARKVM_FAULT_ILLEGAL_NOCOMPRESSED = 2,/**< inst[1:0] != 0b11（只在 ARKVM_NO_COMPRESSED 档出现） */
    ARKVM_FAULT_MISALIGN_FETCH = 3,      /**< pc 未按 ARKVM_FETCH_ALIGN（2；关 C 时 4）对齐 */
    ARKVM_FAULT_MISALIGN_LOAD = 4,       /**< 严格对齐档下非对齐读 */
    ARKVM_FAULT_MISALIGN_STORE = 5,      /**< 严格对齐档下非对齐写 */
    ARKVM_FAULT_FETCH_OOB = 6,           /**< 取指越出 arena 或越出可执行段（W^X 档） */
    ARKVM_FAULT_LOAD_OOB = 7,            /**< 读越界（含空指针） */
    ARKVM_FAULT_STORE_OOB = 8,           /**< 写越界 */
    ARKVM_FAULT_ECALL_BAD = 9,           /**< 服务号不存在 / 参数校验失败 */
    ARKVM_FAULT_STACK_OVERFLOW = 10,     /**< 访问落入栈红区 */
    ARKVM_FAULT_EBREAK = 11,             /**< ebreak */
    ARKVM_FAULT_HOST_ERROR = 13          /**< port 返回不可归一的错误 */
};

/** @brief 陷阱现场：诊断用，不含宿主指针 */
typedef struct arkvm_fault {
    arkvm_u32 code;          /**< arkvm_fault_code */
    arkvm_u32 pc;            /**< 出错指令地址 */
    arkvm_u32 inst;          /**< 指令字（取指失败时为 0） */
    arkvm_u32 addr;          /**< 出错访存地址（非访存类陷阱为 0） */
    arkvm_u32 insns;         /**< 截至出错已执行指令数 */
    arkvm_u8  snapshot_valid;
    arkvm_u32 gpr[32];
} arkvm_fault_t;

/** @brief 统计（M0 起常开；M5 起按 ARKVM_STATS 编译开关裁掉逐指令计数） */
typedef struct arkvm_stats {
    arkvm_u32 insns;         /**< 已执行指令数（跨分片累计） */
    arkvm_u32 loads;
    arkvm_u32 stores;
    arkvm_u32 ecalls;
    arkvm_u32 traps;
    arkvm_u32 yields;        /**< port->yield 调用次数 */
    arkvm_u32 slices;        /**< arkvm_run 被调用次数 */
    arkvm_u32 blocks;        /**< 服务返回 -EAGAIN 的次数（阻塞等待重试） */
    arkvm_u32 wakes;         /**< 阻塞等待后最终成功的次数 */
} arkvm_stats_t;

/* ---------------------------------------------------------------- 轨迹 */

/** @brief 指令轨迹（编译开关；默认 0 = 热循环里一个字节都不编） */
#ifndef ARKVM_TRACE
#define ARKVM_TRACE 0
#endif

/**
* @brief Linux 人格编译开关（0 = 保留，1 = 裁掉；默认 0 保留）
* @details 裁掉的是 a7 = asm-generic 号的整张号表（Cortex-M3 -Os 约 2.9 KB core
*          + 约 0.5 KB 字符串），给 flash 紧的 MCU 档用。
*          裁掉后：装载期传入 `boot->abi == ARKVM_ABI_LINUX` 一律 `IMG_ERR_PARAM`
*          拒装（不会"当 arkvm ABI 悄悄跑错"）；默认档行为逐字节不变。
*/
#ifndef ARKVM_NO_LINUX
#define ARKVM_NO_LINUX 0
#endif

/**
* @brief 一条指令轨迹记录（只在 ARKVM_TRACE=1 档存在）
* @details core 只负责"把发生过的事按条报出来"，格式化与落盘归 port。
*          记录在**指令执行前**发出：pc/inst 是本条的，寄存器副作用尚未发生。
*          回调里不要依赖 vm 的统计计数器——分片内它们是延迟写回的局部量。
*          不含寄存器快照：要寄存器就自己用 arkvm_step + vm.gpr。
*/
typedef struct arkvm_trace_rec {
    arkvm_u32 pc;        /**< 本条指令地址（guest VA） */
    arkvm_u32 inst;      /**< 解码后的 32 位指令字（压缩指令写解压结果） */
    arkvm_u32 seq;       /**< 本条之前已完成的指令数（0 起，与 vm.st.insns 同义） */
    arkvm_u8  len;       /**< 指令字节数：2 或 4 */
    arkvm_u8  pad[3];    /**< 保留（恒 0），凑成 16 字节记录 */
} arkvm_trace_rec_t;

/* ---------------------------------------------------------------- 端口 */

/**
* @brief 宿主端口：core 只经这 6 个回调触碰外界（`ARKVM_TRACE=1` 档再多一个可选 trace）
* @note 指针参数是**已校验过的宿主直指针**（arena + offset），port 可以就地读，
*       但不得保存到本次调用之后（guest 可能随后改写那块内存）。
*/
typedef struct arkvm_port {
    void *ctx;
    /** 服务：nr = 0x10..0x3F（宿主段）或 core 转发的标准服务；返回 0/负 errno */
    arkvm_i32 (*svc)(void *ctx, arkvm_u32 nr, arkvm_u32 sub,
                     const arkvm_word_t *args, arkvm_u32 *out);
    /** 控制台写：fd 1/2；返回写入字节数或负 errno */
    arkvm_i32 (*console_write)(void *ctx, arkvm_u32 fd, const arkvm_u8 *buf, arkvm_u32 len);
    /** 每分片一次：让出 CPU / 喂狗 / 检查预算 */
    void (*yield)(void *ctx, arkvm_u32 insns_done);
    /** 单调微秒；可为 NULL（此时 clock_us 返回 -ENOSYS） */
    arkvm_u64 (*time_us)(void *ctx);
    /** 陷阱：打印遗言；返回后实例结束（core 不再执行 guest） */
    void (*fault)(void *ctx, const arkvm_fault_t *f);
    /** 随机数（可空） */
    arkvm_u32 (*rng)(void *ctx);
#if ARKVM_TRACE
    /** 指令轨迹（每条执行前一次，可 NULL）。非 NULL 时 arkvm_init 才置 ARKVM_CAP_TRACE */
    void (*trace)(void *ctx, const arkvm_trace_rec_t *rec);
#endif
} arkvm_port_t;

/* ---------------------------------------------------------------- 人格 */

/** @brief arkvm 自有 ABI（默认）：a7 = 0x00..0x3F 的服务号 */
#define ARKVM_ABI_ARKVM 0u
/** @brief rv32 Linux 人格：a7 = asm-generic 号（见 core/arkvm_linux.h、docs/linux-abi子集.md） */
#define ARKVM_ABI_LINUX 1u

/* ---------------------------------------------------------------- 可执行段（W^X） */

#define ARKVM_MAX_EXEC_SEG  8

typedef struct arkvm_exec_seg {
    arkvm_u32 lo;
    arkvm_u32 hi;   /* 不含 */
} arkvm_exec_seg_t;

/* ---------------------------------------------------------------- 实例 */

/** @brief 逐指令覆盖计数用：52 条（RV32IM 全家桶 + lr/sc/amo 三类，fence.i 单列） */
#define ARKVM_INS_COUNT 52

/**
* @brief 逐指令命中计数（仅覆盖门禁用）
* @note 默认 0：板上不需要这 164 B，也不该为它付每步一次自增。
*       门禁与单测在编译时加 -DARKVM_COVERAGE=1（见 Makefile）。
*/
#ifndef ARKVM_COVERAGE
#define ARKVM_COVERAGE 0
#endif

typedef struct arkvm_vm {
    /* 架构状态 */
    arkvm_u32 gpr[32];
    arkvm_u32 pc;

    /* 内存 */
    arkvm_u8 *arena;          /**< 宿主侧基址 */
    arkvm_u32 base_va;        /**< guest 视图中 arena 的起始地址 */
    arkvm_u32 size;           /**< arena 字节数（>= 4096） */
    arkvm_u32 heap_start;     /**< 堆起点（guest VA） */
    arkvm_u32 brk;            /**< 当前堆顶（guest VA） */
    arkvm_u32 heap_limit;     /**< 堆上限（= 栈红区底） */
    arkvm_u32 guard_lo;       /**< 栈红区 [lo, hi)：访问即 STACK_OVERFLOW */
    arkvm_u32 guard_hi;
    arkvm_u32 stack_top;
    arkvm_u32 stack_size;
    arkvm_u32 image_end;

    arkvm_exec_seg_t exec_seg[ARKVM_MAX_EXEC_SEG];
    arkvm_u32 exec_seg_count;

    /* 宿主 */
    const arkvm_port_t *port;
    void *port_ctx;

    /* 运行状态 */
    arkvm_u32 slice;          /**< 本片剩余预算 */
    arkvm_u32 exit_code;
    arkvm_fault_t fault;
    arkvm_stats_t st;
#if ARKVM_COVERAGE
    arkvm_u32 hit[ARKVM_INS_COUNT];   /**< 逐指令执行次数（覆盖门禁用，默认不编入） */
#endif

    /* 配置 */
    arkvm_u32 arch;           /**< ARKVM_ARCH_* */
    arkvm_u32 flags;          /**< ARKVM_CAP_* 的运行时集合 */
    arkvm_u8  name[16];           /**< 映像名（basename，NUL 结尾；只用于诊断） */
    arkvm_u32 image_size;
    arkvm_u8  running;
    arkvm_u8  blocked;        /**< 上一次服务调用返回 -EAGAIN（等待中） */
    arkvm_u8  wx_strict;
    arkvm_u8  strict_align;   /**< 1 = 非对齐访存报陷阱（默认 0：软件模拟） */

    /* Linux 人格（ARKVM_ABI_LINUX 才用；默认 ABI 下全部保持 0/不变） */
    arkvm_u32 abi;            /**< ARKVM_ABI_* */
    arkvm_u32 mmap_top;       /**< mmap 向下分配的当前顶（guest VA） */
    arkvm_u16 lx_nosys_nr[3]; /**< 未支持号：首次出现的号（rv32 号最大 278，u16 够） */
    arkvm_u16 lx_nosys_cnt[3];/**< 未支持号：次数（饱和在 65535） */
    arkvm_u32 lx_nosys_total; /**< 未支持调用总次数（含没槽位可记的号） */

    /* A 扩展（M4c）：lr/sc 的保留字。0 = 无保留；否则存"地址 + 1"（地址 0 也有效） */
    arkvm_u32 lx_resv;
} arkvm_vm;

/**
* @brief 装载参数
* @note argc/argv 是**宿主字符串**；core 把它们拷进 guest 栈并构造 argv 数组。
*/
typedef struct arkvm_boot {
    int argc;
    const char *const *argv;
    arkvm_u32 stack_size;     /**< 0 = 默认 8192 */
    arkvm_u32 guard_size;     /**< 0 = 默认 1024 */
    arkvm_u32 wx_strict;      /**< 1 = 取指必须落在 PT_LOAD 可执行段 */
    arkvm_u32 base_va;        /**< arena 起始 guest VA；0 = 默认 0x00010000
                                   （跑 riscv-tests 这类链接在 0x80000000 的映像时用） */
    arkvm_u32 abi;            /**< ARKVM_ABI_ARKVM（0，默认）/ ARKVM_ABI_LINUX（1） */
} arkvm_boot_t;

/* ---------------------------------------------------------------- 接口 */

/** @brief 初始化实例（不装载映像）。成功 0，参数非法 ARKVM_ERR */
int arkvm_init(arkvm_vm *vm, const arkvm_port_t *port, void *port_ctx,
               void *arena, arkvm_u32 size);

/** @brief 重置到"未装载"状态（保留 arena 与 port） */
void arkvm_reset(arkvm_vm *vm);

/**
* @brief 装载错误码（`arkvm_load_elf` / `arkvm_load_elf_stream` 的负返回值）
* @note 错误码是 ABI 的一部分：同一个坏映像，两条装载路径必须返回同一个值。
*/
typedef enum arkvm_image_err {
    ARKVM_IMG_ERR_PARAM  = -1,  /**< 参数非法（空指针、长度不足） */
    ARKVM_IMG_ERR_FORMAT = -2,  /**< ELF 结构不成形（magic/phdr 越界/CRC 不符） */
    ARKVM_IMG_ERR_CLASS  = -3,  /**< 不是 32 位小端 EXEC / 不是 RISC-V */
    ARKVM_IMG_ERR_FLAGS  = -4,  /**< e_flags 不认识、声明无压缩却含压缩指令 */
    ARKVM_IMG_ERR_SEG    = -5,  /**< 段越出 arena 或落进栈红区 */
    ARKVM_IMG_ERR_ENTRY  = -6,  /**< 入口越界/未对齐/不在可执行段 */
    ARKVM_IMG_ERR_INTERP = -7,  /**< 带 PT_INTERP（动态链接，本 VM 不支持） */
    ARKVM_IMG_ERR_SIZE   = -8,  /**< 映像占满 arena，堆放不下 */
    ARKVM_IMG_ERR_STACK  = -9,  /**< 栈 + 红区放不进 arena */
    ARKVM_IMG_ERR_IO     = -10  /**< 分块读源失败（只有流式装载会返回） */
} arkvm_image_err_t;

/**
* @brief 装载 ELF32(RISC-V) 并按 Linux 约定构造栈
* @return 0 成功；负值为装载错误（见 arkvm_image_err_t）
*/
int arkvm_load_elf(arkvm_vm *vm, const void *elf, arkvm_u32 len, const arkvm_boot_t *boot);

/**
* @brief 同一套装载逻辑的**流式**入口：映像不必整块进 RAM
* @details core 只按需向 rd 要字节（每次 ≤ 64 B），校验与写入分两遍：
*          第一遍全部校验完才动 arena，所以读失败不会留下"半个程序"。
*          MCU/VFS 场景：rd 里 open/read 自己的文件，off 是映像内偏移。
* @param total_len 映像总字节数（ELF 的 e_shoff/段偏移都按它做边界检查）
*/
int arkvm_load_elf_stream(arkvm_vm *vm, arkvm_u32 total_len,
                          arkvm_read_fn rd, void *ctx, const arkvm_boot_t *boot);

/** @brief 校验 .arkvm 容器头（不含签名策略）。成功 0，失败负值 */
int arkvm_pack_check(const void *img, arkvm_u32 len, arkvm_u32 *elf_off);

/**
* @brief 容器校验的流式版本：头部与载荷 CRC 都分块算，不需要整块 RAM
* @param elf_off 成功时输出 ELF 载荷在容器内的起始偏移（语义同 arkvm_pack_check）
*/
int arkvm_pack_check_stream(arkvm_u32 total_len, arkvm_read_fn rd, void *ctx,
                            arkvm_u32 *elf_off);

/** @brief 执行至多 slice_insns 条指令：ARKVM_OK / EXIT / TRAP / ERR */
int arkvm_run(arkvm_vm *vm, arkvm_u32 slice_insns);

/** @brief 单步（调试/单测）：同上，但只执行一条 */
int arkvm_step(arkvm_vm *vm);

/** @brief 陷阱码名字（"illegal" 等），用于日志 */
const char *arkvm_fault_name(arkvm_u32 code);

/** @brief 标准的"陷阱 → 遗言"流程：填快照并调 port->fault */
void arkvm_report_fault(arkvm_vm *vm);

/** @brief guest VA → 宿主指针（越界返回 NULL）；len 必须整段有效 */
void *arkvm_guest_ptr(arkvm_vm *vm, arkvm_u32 va, arkvm_u32 len);

#ifdef __cplusplus
}
#endif

#endif /* ARKVM_H */

/* ===== core/arkvm_internal.h ===== */
/**
* @file arkvm_internal.h
* @brief core 内部接口：访存原语、陷阱设置、逐指令编号、CRC32
* @details 四个 .c 共用；不对外暴露。
* @author xw
*/
#ifndef ARKVM_INTERNAL_H
#define ARKVM_INTERNAL_H


/** @brief arena 默认起始 guest VA（与 Ark RTOS 用户态 ELF 档一致） */
#define ARKVM_DEFAULT_BASE   0x00010000u

/**
* @brief 取指/跳转目标的对齐粒度
* @details C 扩展（M4c）后 16 位指令合法，对齐要求从 4 降到 2；
*          `ARKVM_NO_COMPRESSED` 档回到与 M4 一致的 4。
*/
#if defined(ARKVM_NO_COMPRESSED)
#define ARKVM_FETCH_ALIGN    4u
#else
#define ARKVM_FETCH_ALIGN    2u
#endif

/* ---------------------------------------------------------------- 逐指令编号（覆盖门禁） */

enum arkvm_ins_id {
    INS_LUI = 0, INS_AUIPC, INS_JAL, INS_JALR,
    INS_BEQ, INS_BNE, INS_BLT, INS_BGE, INS_BLTU, INS_BGEU,
    INS_LB, INS_LH, INS_LW, INS_LBU, INS_LHU,
    INS_SB, INS_SH, INS_SW,
    INS_ADDI, INS_SLTI, INS_SLTIU, INS_XORI, INS_ORI, INS_ANDI,
    INS_SLLI, INS_SRLI, INS_SRAI,
    INS_ADD, INS_SUB, INS_SLL, INS_SLT, INS_SLTU, INS_XOR, INS_SRL, INS_SRA, INS_OR, INS_AND,
    INS_MUL, INS_MULH, INS_MULHSU, INS_MULHU, INS_DIV, INS_DIVU, INS_REM, INS_REMU,
    INS_LR, INS_SC, INS_AMO,
    INS_FENCE, INS_FENCE_I, INS_ECALL, INS_EBREAK
};

/** @brief 给某条指令记一次命中（覆盖门禁用；关掉时是空操作，不产生代码） */
static inline void arkvm_hit(arkvm_vm *vm, arkvm_u32 id)
{
#if ARKVM_COVERAGE
    vm->hit[id]++;
#else
    (void)vm;
    (void)id;
#endif
}

/* ---------------------------------------------------------------- 陷阱 */

/** @brief 记录一次陷阱（快照在 arkvm_report_fault 时填，省 hot path） */
static inline arkvm_u32 arkvm_trap(arkvm_vm *vm, arkvm_u32 code, arkvm_u32 addr)
{
    vm->fault.code = code;
    vm->fault.addr = addr;
    /* inst 由 exec 在取指成功后填好，这里不动它：反汇编要的是出错那条指令 */
    vm->fault.pc = vm->pc;
    vm->fault.insns = vm->st.insns;
    vm->st.traps++;
    vm->running = 0;
    return ARKVM_TRAP;
}

/* ---------------------------------------------------------------- 访存 */

/** @brief 读 len(1/2/4) 字节到 dst；成功 0，失败已设陷阱返回 ARKVM_TRAP */
int arkvm_mem_read(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len, void *dst);
/** @brief 写 len(1/2/4) 字节；同上 */
int arkvm_mem_write(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len, const void *src);
/**
* @brief 取指：读出本条指令（16 位压缩指令原样放在低 16 位）与长度
* @param inst 指令字；16 位指令只填低 16 位，由 exec 解压
* @param len  2 或 4
* @details 对齐、边界、红区、W^X 四道检查都在这里；exec 的快路径与它逐字同口径。
*/
int arkvm_fetch(arkvm_vm *vm, arkvm_u32 *inst, arkvm_u32 *len);

/**
* @brief arena 线性范围判定（与 mem.c 判定次序唯一的共享实现）
* @return 1 在界内
* @details 只用一次无符号减法：addr 回绕、addr+len 溢出被同一句覆盖。
*/
static inline int arkvm_range_ok(const arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len)
{
    if (len > vm->size) {
        return 0;
    }
    return (arkvm_u32)(addr - vm->base_va) <= (vm->size - len);
}

/** @brief 是否与栈红区 [guard_lo, guard_hi) 相交；1 = 相交 */
static inline int arkvm_in_guard(const arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len)
{
    if (vm->guard_hi <= vm->guard_lo) {
        return 0;
    }
    return (arkvm_u32)(addr - vm->guard_lo) < (vm->guard_hi - vm->guard_lo) ||
           (arkvm_u32)(vm->guard_lo - addr) < len;
}

/* ---------------------------------------------------------------- RVC */

#if !defined(ARKVM_NO_COMPRESSED)
/**
* @brief 16 位压缩指令解压成 32 位；返回 0 表示非法/本档未实现
* @note 装载器用它做 e_flags 的 RVC 位一致性检查（判一条 16 位指令是否
*       真的可执行），所以不能是 static。
*/
arkvm_u32 arkvm_decompress16(arkvm_u32 h);
#endif

/* ---------------------------------------------------------------- 服务 */

/** @brief 单步执行本体（exec.c）；对外入口是 arkvm_step（vm.c） */
int arkvm_step_impl(arkvm_vm *vm);

/**
* @brief 连续执行 n 条（循环在 exec.c 内，省掉每条一次跨 TU 调用）
* @return ARKVM_OK 跑满预算；其它值与 arkvm_step 同义
*/
int arkvm_run_burst(arkvm_vm *vm, arkvm_u32 n);

/** @brief ecall 分发；返回 ARKVM_OK / EXIT / TRAP */
int arkvm_syscall(arkvm_vm *vm);

#if !ARKVM_NO_LINUX
/** @brief Linux 人格的 ecall 分发（a7 = asm-generic 号）；返回 ARKVM_OK/EXIT */
int arkvm_linux_syscall(arkvm_vm *vm);
#endif

/* ---------------------------------------------------------------- 工具 */

arkvm_u32 arkvm_crc32(const void *buf, arkvm_u32 len);
arkvm_u32 arkvm_strnlen_local(const char *s, arkvm_u32 max);

#endif /* ARKVM_INTERNAL_H */

/* ===== core/arkvm_linux.h ===== */
/**
* @file arkvm_linux.h
* @brief rv32 Linux 人格的号表与结构布局（asm-generic，与 Ark RTOS 同源）
* @details 号表口径：`asm-generic/unistd.h`（RISC-V / LoongArch / ARM64 共用）。
*          这里只抄本档真正兑现的那批号，外加 §3 明确不做的号——**抄号不抄语义**，
*          语义以 docs/linux-abi子集.md §2/§4 为准。
*
*          rv32 的特殊之处（与 rv64 不同，抄号时最容易错的一处）：
*            - `mmap` 是 222（asm-generic 的 `__NR_mmap2`），offset 以 4096 字节为单位；
*            - `fstat` 是 80、`newfstatat` 是 79，共用一份 80 字节的 `struct stat`；
*            - 没有 `__NR_open`（56 直接是 openat），也没有单独的 `__NR_stat`。
* @author xw
*/
#ifndef ARKVM_LINUX_H
#define ARKVM_LINUX_H

/* ---------------------------------------------------------------- 号表 */

#define LX_NR_GETCWD            17u
#define LX_NR_DUP               23u
#define LX_NR_FCNTL             25u
#define LX_NR_IOCTL             29u
#define LX_NR_MKDIRAT           34u
#define LX_NR_UNLINKAT          35u
#define LX_NR_OPENAT            56u
#define LX_NR_CLOSE             57u
#define LX_NR_LSEEK             62u
#define LX_NR_READ              63u
#define LX_NR_WRITE             64u
#define LX_NR_READV             65u
#define LX_NR_WRITEV            66u
#define LX_NR_NEWFSTATAT        79u
#define LX_NR_FSTAT             80u
#define LX_NR_EXIT              93u
#define LX_NR_EXIT_GROUP        94u
#define LX_NR_SET_TID_ADDRESS   96u
#define LX_NR_NANOSLEEP         101u
#define LX_NR_CLOCK_GETTIME     113u
#define LX_NR_SCHED_YIELD       124u
#define LX_NR_RT_SIGACTION      134u
#define LX_NR_RT_SIGPROCMASK    135u
#define LX_NR_UNAME             160u
#define LX_NR_GETTIMEOFDAY      169u
#define LX_NR_GETPID            172u
#define LX_NR_GETPPID           173u
#define LX_NR_GETUID            174u
#define LX_NR_GETEUID           175u
#define LX_NR_GETGID            176u
#define LX_NR_GETEGID           177u
#define LX_NR_GETTID            178u
#define LX_NR_BRK               214u
#define LX_NR_MUNMAP            215u
#define LX_NR_MMAP              222u
#define LX_NR_MPROTECT          226u
#define LX_NR_RISCV_FLUSH_ICACHE 259u
#define LX_NR_PRLIMIT64         261u
#define LX_NR_GETRANDOM         278u

/* 明确不做（第一次调用回 -ENOSYS 并记账） */
#define LX_NR_CLONE             220u
#define LX_NR_FUTEX             98u
#define LX_NR_EXECVE            221u
#define LX_NR_RT_SIGRETURN      139u

/* ---------------------------------------------------------------- errno（Linux 原值） */

#define LX_EPERM                1
#define LX_ENOENT               2
#define LX_EIO                  5
#define LX_EBADF                9
#define LX_EAGAIN               11
#define LX_ENOMEM               12
#define LX_EFAULT               14
#define LX_EEXIST               17
#define LX_ENODEV               19
#define LX_ENOTDIR              20
#define LX_EISDIR               21
#define LX_EINVAL               22
#define LX_ENOTTY               25
#define LX_ERANGE               34
#define LX_ENOSYS               38
#define LX_ENOTEMPTY            39
#define LX_EOPNOTSUPP           95

/* ---------------------------------------------------------------- open / mmap / clock */

#define LX_O_RDONLY             0x0000u
#define LX_O_WRONLY             0x0001u
#define LX_O_RDWR               0x0002u
#define LX_O_CREAT              0x0040u
#define LX_O_EXCL               0x0080u
#define LX_O_TRUNC              0x0200u
#define LX_O_APPEND             0x0400u
#define LX_O_NONBLOCK           0x0800u
#define LX_O_DIRECTORY          0x0020000u
#define LX_O_CLOEXEC            0x0080000u

#define LX_PROT_READ            0x1u
#define LX_PROT_WRITE           0x2u
#define LX_MAP_PRIVATE          0x02u
#define LX_MAP_FIXED            0x10u
#define LX_MAP_ANONYMOUS        0x20u

#define LX_CLOCK_REALTIME       0u
#define LX_CLOCK_MONOTONIC      1u
#define LX_CLOCK_MONOTONIC_RAW  4u
#define LX_CLOCK_BOOTTIME       7u

#define LX_TIOCGWINSZ           0x5413u
#define LX_FIONBIO              0x5421u

#define LX_AT_FDCWD             (-100)

/* ---------------------------------------------------------------- 结构布局（rv32） */

/** @brief `struct utsname`：6 个 65 字节字段，共 390 字节 */
#define LX_UTS_LEN              65u
#define LX_UTS_SIZE             390u

/** @brief `struct timespec` / `struct timeval`（rv32：两个 32 位） */
#define LX_TIMESPEC_SIZE        8u
#define LX_TIMEVAL_SIZE         8u

/** @brief `struct iovec`（rv32：base/len 各 4 字节） */
#define LX_IOV_SIZE             8u
#define LX_IOV_MAX              8u
#define LX_IOV_TOTAL_MAX        4096u   /* 单次 readv/writev 的总长上限（docs §2） */

/** @brief `struct winsize`：rows/cols/xpixel/ypixel */
#define LX_WINSIZE_SIZE         8u

/**
* @brief rv32 `struct stat` 的字节偏移（asm-generic，32 位，共 80 字节）
* @note 只写 musl 真会读的那几个字段：模式、长度、时间戳与 inode。
*       其余槽位填 0——比猜测"内核会填什么"更安全。
*/
#define LX_ST_DEV               0u
#define LX_ST_INO               4u
#define LX_ST_MODE              8u
#define LX_ST_NLINK             12u
#define LX_ST_UID               16u
#define LX_ST_GID               20u
#define LX_ST_RDEV              24u
#define LX_ST_SIZE              32u
#define LX_ST_BLKSIZE           36u
#define LX_ST_BLOCKS            40u
#define LX_ST_ATIME             44u
#define LX_ST_ATIME_NSEC        48u
#define LX_ST_MTIME             52u
#define LX_ST_MTIME_NSEC        56u
#define LX_ST_CTIME             60u
#define LX_ST_CTIME_NSEC        64u
#define LX_ST_SIZE_BYTES        80u

/** @brief `struct rlimit64`：cur/max 各 8 字节 */
#define LX_RLIMIT64_SIZE        16u
#define LX_RLIMIT_STACK         3u

#define LX_S_IFREG              0x8000u
#define LX_S_IFDIR              0x4000u
#define LX_S_IFCHR              0x2000u

/* ---------------------------------------------------------------- 未支持号记账 */

/** @brief 只记前 8 个不同的未支持号，够看"真二进制最想要什么" */
#define LX_NOSYS_SLOTS          3u

#endif /* ARKVM_LINUX_H */

/* ===== svc/arkvm_svc_hub.h ===== */
/**
* @file arkvm_svc_hub.h（宿主侧）
* @brief 可移植服务中枢：把 include/arkvm_svc.h 里的号段实现成一份与 OS 无关的 C
* @details 定位
*
*          1) 这是**参考实现**，也是 PC 端口与单测用的实体。它自己不做调度：
*             拿不到资源就回 -ARKVM_EAGAIN，靠 core 退 pc + 让出来重试，
*             所以同一份代码在裸机（让出 = 空操作）、RTOS（让出 = delay 0）、
*             PC（让出 = 推进虚拟时钟）上语义一致。
*          2) 板上若已有内核原语（Ark RTOS 的 sem/mq/event/timer），port 可以
*             直接映射到内核对象而不使用本文件——号与语义仍以 include/
*             include/arkvm_svc.h 为准，两套实现必须过同一组 ABI 用例。
*          3) 内存全部静态：对象表、MQ 环形缓冲、池位图、每实例 fd 表都在
*             arkvm_svc_t 里，宿主只要给一块结构体（一般放 .bss）。
*
*          文件与网络走 host 回调（arkvm_svc_host_t）：这两个子系统在不同宿主上
*          差异太大，写死一份实现只会挡路。回调为空时一律 -ENOSYS。
*
* @note 不 include <string.h>：core 系保持 -nostdinc 可编。
* @author xw
*/
#ifndef ARKVM_SVC_HUB_H
#define ARKVM_SVC_HUB_H


#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- 容量（可覆盖） */

/** @brief 同时存在的服务对象数（信号量/互斥/条件/队列/定时器/内存池共用） */
#ifndef ARKVM_SVC_MAX_OBJECTS
#define ARKVM_SVC_MAX_OBJECTS  8
#endif
/** @brief 同时挂接的 VM 实例数 */
#ifndef ARKVM_SVC_MAX_INST
#define ARKVM_SVC_MAX_INST     4
#endif
/** @brief 每实例打开的文件/套接字描述符数 */
#ifndef ARKVM_SVC_MAX_FD
#define ARKVM_SVC_MAX_FD       8
#endif
/** @brief 单个消息队列的环形缓冲字节数（cap*esz 必须 ≤ 它） */
#ifndef ARKVM_SVC_MQ_BYTES
#define ARKVM_SVC_MQ_BYTES     256
#endif
/** @brief 单个内存池的最大块数（位图容量） */
#ifndef ARKVM_SVC_POOL_BLOCKS
#define ARKVM_SVC_POOL_BLOCKS  256
#endif

/* ---------------------------------------------------------------- 宿主回调 */

/**
* @brief 文件与网络：由 port 提供，全空 = 这两个服务回 -ENOSYS
* @note 路径是**宿主 NUL 结尾字符串**（已从 guest 拷进栈上小缓冲，最长 96）；
*       缓冲是**宿主直指针**（已校验过 arena 范围），port 可以直接读写。
*/
typedef struct arkvm_svc_host {
    void *ctx;

    /* ---- 文件系统 ---- */
    arkvm_i32 (*fs_open)(void *ctx, const char *path, arkvm_u32 flags, arkvm_u32 mode);
    arkvm_i32 (*fs_read)(void *ctx, arkvm_i32 fd, void *buf, arkvm_u32 len);
    arkvm_i32 (*fs_write)(void *ctx, arkvm_i32 fd, const void *buf, arkvm_u32 len);
    arkvm_i32 (*fs_close)(void *ctx, arkvm_i32 fd);
    arkvm_i32 (*fs_seek)(void *ctx, arkvm_i32 fd, arkvm_i32 off, arkvm_u32 whence,
                         arkvm_u32 *pos);
    arkvm_i32 (*fs_stat)(void *ctx, const char *path, arkvm_stat_t *st);
    arkvm_i32 (*fs_unlink)(void *ctx, const char *path);
    arkvm_i32 (*fs_mkdir)(void *ctx, const char *path);

    /* ---- 网络 ---- */
    arkvm_i32 (*net_socket)(void *ctx, arkvm_u32 domain, arkvm_u32 type, arkvm_u32 proto);
    arkvm_i32 (*net_connect)(void *ctx, arkvm_i32 fd, const arkvm_sockaddr_t *sa);
    arkvm_i32 (*net_send)(void *ctx, arkvm_i32 fd, const void *buf, arkvm_u32 len,
                          arkvm_u32 flags);
    arkvm_i32 (*net_recv)(void *ctx, arkvm_i32 fd, void *buf, arkvm_u32 len, arkvm_u32 flags);
    arkvm_i32 (*net_close)(void *ctx, arkvm_i32 fd);
    arkvm_i32 (*net_bind)(void *ctx, arkvm_i32 fd, const arkvm_sockaddr_t *sa);
    arkvm_i32 (*net_listen)(void *ctx, arkvm_i32 fd, arkvm_u32 backlog);
    arkvm_i32 (*net_accept)(void *ctx, arkvm_i32 fd, arkvm_sockaddr_t *sa);

    /** @brief 单调微秒（定时器与超时用）；为空时用内部计数（每次调用 +1000） */
    arkvm_u32 (*now_us)(void *ctx);

    /* ---- 0.2.0 追加（一律加在**末尾**，不许插进中间）-------------------------
       理由：已经接进去的宿主（比如 Ark RTOS）用的是**位置初始化**。新字段插在
       中间会把人家的 now_us 顶到别的槽位，症状是定时器/超时突然不按节拍走，
       而且编译期一声不响。追加在末尾时，老代码少给两个值 = 两个回调为 NULL =
       GETCWD/FSTAT 回 -ENOSYS，行为可预期。 */
    /** @brief 取当前工作目录；写 NUL 结尾字符串，返回**含结尾 0**的长度；失败回负 errno */
    arkvm_i32 (*fs_getcwd)(void *ctx, char *buf, arkvm_u32 len);
    /** @brief 按 fd 取状态（fd 是宿主 fd，已由中枢把 guest fd 映射过来） */
    arkvm_i32 (*fs_fstat)(void *ctx, arkvm_i32 fd, arkvm_stat_t *st);
    /** @brief 删目录（0.3.2 追加，与 fs_mkdir 成对）；为空时 RMDIR 回 -ENOSYS */
    arkvm_i32 (*fs_rmdir)(void *ctx, const char *path);
    /** @brief 改名/移动（0.3.3 追加）；为空时 RENAME 回 -ENOSYS */
    arkvm_i32 (*fs_rename)(void *ctx, const char *from, const char *to);
} arkvm_svc_host_t;

/* ---------------------------------------------------------------- 对象 */

/** @brief 对象类型 */
enum arkvm_svc_kind {
    ARKVM_OBJ_FREE = 0,
    ARKVM_OBJ_EVENT,
    ARKVM_OBJ_SEM,
    ARKVM_OBJ_MUTEX,
    ARKVM_OBJ_COND,
    ARKVM_OBJ_MQ,
    ARKVM_OBJ_TIMER,
    ARKVM_OBJ_POOL
};

/** @brief 一个服务对象（各类型的字段复用，按 kind 解释） */
typedef struct arkvm_svc_obj {
    arkvm_u16 kind;
    arkvm_u16 gen;            /**< 代数：句柄的高位，防"销毁后又重建"被老句柄命中 */
    arkvm_u8  manual_clear;   /**< event：不自动清位 */
    arkvm_u8  reload;         /**< timer：自动重装 */
    arkvm_u8  armed;          /**< timer：已启动 */
    arkvm_u8  closed;         /**< 销毁中的占位 */

    arkvm_u32 owner;          /**< mutex：持有者实例号 + 1（0 = 未持有） */
    arkvm_u32 bits;           /**< event：当前位图 */
    arkvm_u32 count;          /**< sem 计数 / mq 条目数 / pool 已用块数 */
    arkvm_u32 cap;            /**< sem 上限 / mq 容量 / pool 块数 */
    arkvm_u32 esz;            /**< mq 单条字节数 / pool 块大小 */
    arkvm_u32 va;             /**< pool 区域 VA */
    arkvm_u32 len;            /**< pool 区域字节数 */
    arkvm_u32 period_us;      /**< timer 周期 */
    arkvm_u32 expire_us;      /**< timer 下次到期（0 = 未装载） */
    arkvm_u32 head;           /**< mq 读位置 */
    arkvm_u32 tail;           /**< mq 写位置 */
    arkvm_u32 waiters;        /**< 等待者位图（实例号） */

    arkvm_u32 map[(ARKVM_SVC_POOL_BLOCKS + 31u) / 32u];  /**< pool 位图（1 = 已用） */
    arkvm_u8  buf[ARKVM_SVC_MQ_BYTES];                   /**< mq 环形缓冲 */
} arkvm_svc_obj_t;

/** @brief 服务中枢（静态分配，大小与上面几个容量宏成正比） */
typedef struct arkvm_svc {
    arkvm_svc_host_t host;

    arkvm_svc_obj_t objs[ARKVM_SVC_MAX_OBJECTS];

    struct {
        arkvm_vm *vm;
        arkvm_u8  used;
        arkvm_i32 fd[ARKVM_SVC_MAX_FD];   /**< guest fd → 宿主 fd（-1 空闲） */
        arkvm_u8  fd_kind[ARKVM_SVC_MAX_FD]; /**< 0 空闲 / 1 文件 / 2 套接字 */
        arkvm_u32 wait_handle;            /**< 正在等哪个对象（0 = 不在等） */
        arkvm_u32 wait_deadline;          /**< 0 = 无限；否则绝对微秒 */
    } inst[ARKVM_SVC_MAX_INST];

    arkvm_u32 now_us;
} arkvm_svc_t;

/* ---------------------------------------------------------------- 接口 */

/** @brief 初始化（host 可为 NULL 或全空） */
int arkvm_svc_init(arkvm_svc_t *s, const arkvm_svc_host_t *host);

/**
* @brief 挂接一个 VM 实例（分配实例号，清空 fd 表）
* @return 实例号（>=0）或 -ENOMEM
*/
int arkvm_svc_attach(arkvm_svc_t *s, arkvm_vm *vm);

/** @brief 摘下实例：关闭它打开的文件/套接字，撤销等待登记 */
void arkvm_svc_detach(arkvm_svc_t *s, int inst);

/**
* @brief 服务分发（port 的 svc 回调里直接转给它）
* @param inst arkvm_svc_attach 返回的实例号
* @return 0 / 负 errno；-ARKVM_EAGAIN 表示"稍后重试"，core 会自动退 pc 让出
*/
arkvm_i32 arkvm_svc_call(arkvm_svc_t *s, int inst, arkvm_u32 nr, arkvm_u32 sub,
                         const arkvm_word_t *args, arkvm_u32 *out);

/** @brief 推进时间（定时器到期、超时判定）；now_us = 0 时用内部计数 */
void arkvm_svc_tick(arkvm_svc_t *s, arkvm_u32 now_us);

/** @brief 服务号是否属于本层（0x10..0x2F） */
int arkvm_svc_owns(arkvm_u32 nr);

#ifdef __cplusplus
}
#endif

#endif /* ARKVM_SVC_HUB_H */

#endif /* ARKVM_AMALGAM_H */
