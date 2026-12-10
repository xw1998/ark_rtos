# 望获OS 宣称「完全兼容 Linux 程序」是怎么做到的

> 调研日期：2026-12-10。资料来源：onewos.com 官方介绍与新闻页、国科环宇（ucas.com.cn）新闻、
> 搜狐技术文《望获实时Linux：亚微秒级系统响应的实现方法》、zepLinux v0.6 发布文、
> GitHub `ucas-linux/OneWo-zepLinux` README。
> 本文只做技术路径剖析，不评价产品水平；末节与 Ark RTOS 自身路线对照。

## 0. 结论先行

望获OS 不是「一个 OS」，而是三条产品线，**「兼容 Linux 程序」的实现方式完全不同**：

| 产品线 | 内核底座 | 兼容层次 | 能不能直接跑现成 ELF |
| --- | --- | --- | --- |
| 望获实时 Linux（rtLinux） | **原版 Linux 宏内核**（打实时补丁 + Isolator 核隔离） | **身份等同**（Linux 内核 ABI + glibc/musl + 同一套 syscall） | 能，几乎没有改动 |
| 望获实时 Euler（rtEuler） | openEuler 内核 + 同款实时化 | 同上 | 能 |
| zepLinux | **Zephyr RTOS** + 自研 Linux 兼容层 | **源码/接口级**（Linux 风格 API） | **不能**，需要按 POSIX 接口重编 |

所以「完全兼容 Linux 程序」这句话在 rtLinux 上是**成立且廉价的**——因为它本来就是 Linux；
真正需要工程的只有「把 Linux 变成微秒级实时」这一件事。zepLinux 上则是另一句更弱的话：
**Linux Style RTOS**，兼容的是**接口**，不是二进制。

## 1. 路线一：rtLinux —— 兼容靠「我就是 Linux」，难点全在实时化

### 1.1 兼容性的来源

- 内核就是 Linux 主线（含 PREEMPT_RT 路线），**syscall 号、结构体布局、ABI 与上游一致**，
  glibc / musl 原样可用。
- 因此 `apt install` 下来的二进制、交叉编译出来的 aarch64/loongarch64 ELF、脚本、Python 包，
  全部按原样跑。**没有兼容层，也就没有兼容层的语义漂移**。
- 这是「身份等同（identity）」而不是「模拟（emulation）」：不存在「支持了 90% syscall」这种说法。

### 1.2 真正的工程：Isolator 亚微秒实时化

Linux 宏内核的实时性瓶颈是**中断、tick、IPI 和 cache/TLB 干扰**。望获的做法（公开资料）：

1. **CPU 隔离**：`isolcpus` 把目标核从调度器通用域里摘出来，业务线程独占。
2. **抢占优先级顶格**：目标进程跑 `SCHED_FIFO` 优先级 99，内核线程不得抢占。
3. **中断迁走**：`irqaffinity` 把外设中断绑到非隔离核，隔离核上不投递普通 IRQ。
4. **屏蔽时钟中断与 IPI**：改造内核，在隔离核上关掉 tick 与核间中断，
   避免「进中断 → iret → 缓存污染」这条抖动主源。
5. **外设寄存器映射改属性**：`ioremap_np` 映射为 `MT_DEVICE_nGnRnE`
   （不缓存、不预取、不写合并），去掉 MMU 层面的不确定延迟。
6. **外设使能中断但 CPU 屏蔽**：设备侧照常产生中断状态，CPU 侧不响应，
   驱动改用**轮询**中断控制器——把「中断延迟」换成「可计算的轮询周期」。
7. **关键代码手写汇编、只用通用寄存器**：避免编译器插入访存/栈操作，
   把关键段的执行时间做成常数。

### 1.3 实测指标与边界

- 官网/新闻给出的数字：24 小时连续运行，**最大延迟 ~500 ns、最小 ~410 ns、抖动 ~90 ns**
  （集成在 WangHuo v2.4.0 phytium beta 中）。
- 这个量级**不是 PREEMPT_RT 能达到的**（后者典型几十微秒），说明确实做了「核隔离 + 关中断 + 轮询」的
  非通用改造。代价也明确：
  - 隔离核上的外设只能轮询，**吞吐/CPU 占用换延迟**；
  - 核隔离意味着**通用 Linux 调度语义被局部放弃**（隔离核上跑的不是普通进程模型）；
  - 只在被适配的 SoC/外设上成立（飞腾等）。
- 换句话说：**「完全兼容 Linux」和「亚微秒实时」是两个核上互斥的诉求**，
  望获的办法是**按核切分**——非隔离核保留完整 Linux 语义，隔离核放弃通用性换取确定性。

## 2. 路线二：zepLinux —— Zephyr 内核 + Linux 接口兼容层

### 2.1 定位

仓库 `ucas-linux/OneWo-zepLinux`，Apache-2.0，v0.6。官方定位是 **Linux Style RTOS**：
给 MCU 级（无 MMU）平台一个「写起来像 Linux」的开发体验，**不是** ELF 二进制兼容。

### 2.2 调度：把 Linux 调度器做成 Zephyr 的第 4 种可插拔就绪队列

`CONFIG_SCHED_LINUX` 打开后，形成四级队列：

```
DL(EDF/CBS) -> RT(FIFO/RR) -> CFS(vruntime) -> Idle
```

即把 Linux 的 sched_dl / sched_rt / sched_fair / idle 语义映射成 Zephyr 的 ready queue 实现，
任务结构体带 `sched_class` 与对应调度实体（vruntime、deadline、runtime 等）。

### 2.3 接口：39 个 Linux/POSIX API

- 线程/进程：`pthread_create/join/exit`、`fork`、`execve`、`exit`、`wait`、`waitpid`、`posix_spawn`
- 调度：`sched_setscheduler/getpriority/sched_yield`、`nice`
- 信号：`signal`、`kill`、`raise`、`alarm`、`timer_create/settime/delete`
- 内存：`malloc/realloc/free`（基于 Zephyr heap，无 MMU 保护）
- 文件：`open/close/read/write/lseek/ioctl`，VFS 下挂 `ramfs`、`flashfs`（`/tmp` 等）
- IPC/同步：`pipe`、`select`、`poll`、`epoll`（轻量实现）
- 时间/环境：`clock_gettime`、`getenv`、`getuid`

### 2.4 进程与信号模型（无 MMU 的真进程语义怎么凑出来）

- `pid_table[]` 全局进程表，每进程一个 PCB（含 fd 表、cwd、环境、退出码、父 pid）。
- 每进程独立 `signal_state`：`pending_mask` / `blocked_mask` / `handlers[]`；
  支持 21 个信号；`Ctrl+C` 只把 `SIGINT` 投给**前台**进程，`Ctrl+D` 用 `SIGSTOP/SIGCONT` 做作业控制。
- `fork` 是**地址空间共享/浅拷贝**（无 MMU 不能真 COW），`execve` 换镜像并保留 pid；
  所以语义「像」Linux，但**保护与隔离弱于 Linux**。

### 2.5 另一条腿：字节码应用层

除 C 应用外，zepLinux 带一个**字节码解释器**和「独立应用层」：
上位机编译成字节码，串口上传即可运行，**不必重烧整机固件**——这是 MCU 场景很实用的取舍。

### 2.6 适配平台

- STM32F401RE（Rocket-Pi，Cortex-M4）
- AS32X601（RISC-V 32，ANSIC-EVB601）

## 3. 两条路线与 Ark RTOS 的对照

| 维度 | 望获 rtLinux | zepLinux | Ark RTOS（本项目） |
| --- | --- | --- | --- |
| 内核 | Linux 宏内核 | Zephyr | 自研 RTOS 内核 |
| 兼容层次 | 二进制（= 就是 Linux） | 源码/接口级 | **二进制 ELF + Linux syscall ABI** |
| 需要 MMU | 是 | 否 | **是（LA64 分页）** |
| 动态链接 | 系统 ld.so | 无 | 自研 ELF 装载器 + `PT_INTERP` 窗口 + musl `libc.so` |
| 实时性手段 | 核隔离 + 关中断 + 轮询 | 优先级调度 | RTOS 原生优先级 + tickless |
| 主要代价 | 隔离核放弃通用语义 | 无保护、无二进制兼容 | 解释器窗口尺寸、syscall 覆盖面 |

**要点**：Ark RTOS 走的其实**比 zepLinux 更硬的一条路**——不要求应用重编，
而是在 LA64 上提供 `PT_INTERP` 解释器窗口 + musl `libc.so` + 真实 syscall ABI，
让现成 Linux 动态链接 ELF 直接跑（`musl-dyn` 门禁：`/lib/libc.so` 794 KB 落在 1 MiB INTERP 窗口内，
hello/argc/exit code/lxstat 全部实测）。代价是必须要有 MMU 与分页，且 syscall 面要逐个补齐。

望获 rtLinux 的启示反过来也成立：**「完全兼容」最省力的实现是「不要造兼容层」**——
但那就必须背上整个 Linux 的实时性改造债，而那条债（核隔离、轮询、非通用语义）对 RTOS 项目不可继承。

## 4. 参考

- <https://www.onewos.com/> · <https://www.onewos.com/news/38> · <https://www.onewos.com/solution>
- <https://www.sohu.com/a/931182354_122486766>（Isolator 细节）
- <https://www.ucas.com.cn/news/93> · <https://www.ucas.com.cn/news/101>
- <https://github.com/ucas-linux/OneWo-zepLinux>
- <https://devpress.csdn.net/awstech/6aa3bbe848977663a5debb41.html>（zepLinux v0.6）
