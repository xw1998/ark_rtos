# T27：pidfd 族真语义（选型与判据，起批前冻结）

> 用途：先把「这一批改哪几个号、改成什么样、怎么算过」钉死，再动手写代码。
> 判据冻结后不许因为跑出来不好看而放宽；读数出来之后只允许往上提基线。

## 1. 选型：为什么是 pidfd 族

号表已经是 327/327 = 100%（§3 读数），这一批不是补号，是**补语义**。pidfd 三个号
（`pidfd_open` 434 / `pidfd_send_signal` 424 / `pidfd_getfd` 438）名义上「已实现」，
但 T4 那一版只做到「能开一个 fd、能往它对应的 pid 投一个信号」，Linux 上 pidfd 的
**全部用途**都还兑现不了：

| 能力 | Linux 语义 | 本层 T4 版现状 | 结论 |
|------|-----------|----------------|------|
| `pidfd_open(pid, flags)` | pid 不存在 → `-ESRCH`；`flags` 只认 `PIDFD_NONBLOCK` | 只查 `1..TASK_MAX_NUM` 范围，**已退出/空槽的 pid 照样给 fd**；`flags != 0` 一律 `-EINVAL` | 假成功：开出一个永远指向死人的句柄 |
| pidfd 的可等待性 | 目标退出后 `poll`/`select`/`epoll` 报 `POLLIN`，且**一直**可读 | `lx_sel_rd_ready()` 里 `LX_FD_PIDFD` 固定 `return 0u`（注释写「没有事件源」） | 假死：`poll(pidfd)` 永远等不到，pidfd 的核心用途为零 |
| `pidfd_send_signal(fd, sig, info, flags)` | `info` 可带 `siginfo`（`si_code > 0` → `-EINVAL`，`si_code <= 0` 原样投递） | `info != NULL` → `-ENOSYS` | 少一条真实程序（systemd / 容器运行时）会走的路 |
| `pidfd_getfd(fd, targetfd, flags)` | 无 `ptrace` 权限 → `-EPERM`，有权限 → 复制目标进程的 fd | 恒 `-EPERM`（当时理由是「本层没有 ptrace」） | 半真：本层其实**每个进程有独立 fd 表**，复制是能真做的 |
| `waitid(P_PIDFD, fd, ...)` | 用 pidfd 等子进程退出（5.4 起） | `idtype` 只认 `P_ALL`/`P_PID`，`P_PIDFD` → `-EINVAL` | 缺闭环：pidfd 开了却不能用它等 |

所以这一批选的是这三号 + 一个已有号（`waitid` 95）的 `P_PIDFD` 分支 +
`poll/select/epoll` 对 pidfd 的就绪判定。选它而不是别的号，理由有三条：

1. **它是真缺口，不是粉饰**：上面五条每条都能在本层现有的机制里真兑现——
   任务表有 `status`/`generation`（判断死活与任务号复用）、fd 表是**每进程
   独立**的（`s_proc[slot].fd[]`，复制是真复制）、`siginfo` 有 `code/pid` 槽
   （`lx_sig_detail`）、`s_child[]` 有子进程记账（`P_PIDFD` 能接进同一条等待通路）。
2. **它没有新底层依赖**：不需要分页、不需要中断、不需要新端口原语，全部落在
   `arkrtos_linux_abi.c` 一层里，风险面小、可裁剪、不动端口。
3. **它能被机械判死**：每个分支都给确定的 errno，就绪语义可以被「子进程真的
   退出」这一事件区分真假（反假绿见 §2.2）。

### 1.1 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`
  - `lx_pidfd_open()`（约 21950 行）/ `lx_pidfd_send_signal()`（约 21990 行）
  - `px_pidfd_getfd` 无实体，分发表里直接 `rc = -LX_EPERM`（约 31752 行）
  - `lx_sel_rd_ready()` 的 `case LX_FD_PIDFD: return 0u;`（约 19428 行）
  - `lx_waitid()` 的 `idtype` 白名单（约 17420 行）
  - `arkrtos_linux_abi_reset()` 未清 `s_pidfd[]`（对象池跨镜像泄漏，顺手修）

## 2. 判据（起批前冻结，逐条可机械判定）

编号 C1–C12。「过」的定义是：`tools/linux_abi_gate.py`、`tools/fork_gate.py`、
`tools/coverage_gate.py` 与全量 `ci_gate` 全绿，且 §2.2 的坏样本全部被判红。

### 2.1 正向判据

- **C1 pid 判序**：`pidfd_open(0)`、`pidfd_open(-1)` → `-EINVAL`（Linux 先判
  `pid <= 0`）；`pid > ARKRTOS_TASK_MAX_NUM` → `-ESRCH`。
- **C2 死活判定**：目标不是「Linux 视角的活进程」→ `-ESRCH`。定义：`pid` 等于
  当前任务，或（`lx_proc_find(pid) >= 0` **且** 任务表该槽 `status != INVALID`）。
  空槽 / 已退出 / 从未绑定进程状态的任务一律 `-ESRCH`。FORK 档还要代次一致
  （代次不符 = 上一位同号任务，`-ESRCH`）。
- **C3 flags 位表**：`0` 与 `PIDFD_NONBLOCK`（`0x800`）接受；其余（含 `1`、
  `O_CLOEXEC` 0x80000）→ `-EINVAL`。理由：Linux `pidfd_open` 的第一句就是
  `if (flags & ~PIDFD_NONBLOCK) return -EINVAL;`，`O_CLOEXEC` 由 `fcntl(F_SETFD)` 设。
- **C4 NONBLOCK 落地**：`PIDFD_NONBLOCK` 打开后 `fcntl(F_GETFL)` 的
  `O_NONBLOCK` 位为 1；不带时为 0。
- **C5 fd 生命周期**：`dup(pidfd)` 得到新 fd 且两者都指向同一对象；关掉其中一个
  另一个仍可用（`send_signal` 0 号探测回 0）；槽位在上一个关掉后能复用；
  对象池 `LX_PIDFD_MAX=2` 满时第 3 个 `-ENFILE`。
- **C6 就绪语义（正向）**：目标**活着**时 `poll(pidfd, POLLIN)` 不就绪；
  目标**退出后** `poll` 报 `POLLIN`；退出后再次 `poll` 仍报（持续就绪）。
  `select` 与 `epoll_wait` 走同一条判定，必须给出同一结论。
- **C7 read/write 不变**：`read(pidfd)` / `write(pidfd)` 仍是 `-EINVAL`（Linux 同）。
- **C8 send_signal 基本盘**：`sig == 0` 只做存在性探测（活着回 0、已退出
  `-ESRCH`、不发信号）；`sig >= LX_NSIG` → `-EINVAL`；`flags != 0` → `-EINVAL`；
  fetch 失败/非 pidfd → `-EBADF` / `-EINVAL`。
- **C9 send_signal 带 siginfo**：`info != NULL` 时读 128 字节 `siginfo`；
  `si_code > 0` → `-EINVAL`（不许用户伪造内核来源）；`si_code == 0` 按 `SI_USER`
  投递；`si_code < 0` 原样作为 `si_code` 投递；目标 handler 读到的 `si_pid`
  恒为发送者任务号、`si_uid` 恒 0。坏指针 `-EFAULT`（且不投递）。
- **C10 getfd 真实现**：`flags != 0` → `-EINVAL`；pidfd 无效 `-EBADF`、非 pidfd
  `-EINVAL`、目标已退出 `-ESRCH`；`targetfd` 在**目标进程**的 fd 表里不存在
  → `-EBADF`；目标 `prctl(PR_SET_DUMPABLE, 0)` 且不是自己 → `-EPERM`（Linux 无
  `CAP_SYS_PTRACE` 时的同义答复）；成功 → 当前进程拿到**新 fd**，指向同一对象
  （管道要真加读者/写者计数、对象类 fd 要真加 refs），两个 fd 可分别 close。
- **C11 waitid(P_PIDFD)**：`id` 是 pidfd；fd 无效 `-EBADF`、非 pidfd `-EINVAL`；
  解析出目标 pid 后走与 `P_PID` **同一张** `s_child[]` 记账：不是自己的儿子
  → `-ECHILD`；已退出 → 回 0 且 `siginfo` 的 `si_code/si_status/si_pid` 与
  `P_PID` 版逐字段相同（`WNOWAIT`/`WNOHANG` 语义一致）；`P_PGID` 仍是 `-EINVAL`。
- **C12 reset 不泄漏**：`arkrtos_linux_abi_reset()` 清 `s_pidfd[]` 全池；换镜像
  后新程序 pidfd 槽可用（不会因为上一程序残留撞 `-ENFILE`）。

### 2.2 反假绿（每一条都必须能被门禁判红）

1. **就绪不是恒真**：夹具里先 `poll` 活着的儿子（必须不就绪）→ 再 `wait` 它退出
   → 再 `poll`（必须就绪）。门禁的坏样本把「第一次 poll」的期望改成就绪，必须红。
2. **就绪由真事件触发**：坏样本把子进程那一行退出读数删掉（没有真退出）却保留
   「退出后就绪」结论，必须红。
3. **ESRCH 不是 0**：坏样本把 `pidfd_open(已退出 pid)` 的期望从 `-ESRCH` 改成
   `>= 3`，必须红。
4. **getfd 是真复制**：坏样本把「复制后写管道、原 fd 也读到同一份数据」改成
   「复制失败也 ok」，必须红。
5. **P_PIDFD 不是 P_PID 的马甲**：坏样本删掉 pidfd 解析、直接把 id 当 pid 用，
   在「id 是 fd 号、与 pid 不同」的夹具上必须红。

## 3. 诚实边界（预登记，完成时原文进 §3.2）

1. **pidfd 只指向「Linux 视角的进程」**：自身，或 fork 出来且已绑定进程状态的
   任务。别的 RTOS 任务没有 Linux 进程状态、信号投不进去，`pidfd_open` 对它
   如实 `-ESRCH`——开一个用不了的句柄不是兼容，是假绿。
2. **没有 ptrace / uid 模型**：`pidfd_getfd` 不做 `PTRACE_MODE_ATTACH_REALCREDS`
   的 uid 比对（全机同一身份），只按「目标是否 `dumpable`」区分——
   `PR_SET_DUMPABLE 0` 的目标如实 `-EPERM`，其余放行。这与「同 uid、可 dump
   的进程在 Linux 上允许 attach」一致，但**不是**完整的权限模型。
3. **就绪只表达「已退出」**：Linux 的 pidfd 还能表达 thread-group 事件
   （`PIDFD_THREAD`）；本层没有线程组信号语义，只报退出，不报 stop/continue。
4. **`si_uid` 恒 0**：本层无 uid 模型，与 `waitid` 现有口径一致。
5. **`P_PIDFD` 只能等自己的儿子**：与本层 `s_child[]` 记账同一口径；Linux 里
   「等非子进程的 pidfd」本来就是 `-ECHILD`。
6. **对象池上限仍是 2**（`LX_PIDFD_MAX`）：不因为补语义就把 `.bss` 铺大；
   满了如实 `-ENFILE`。
7. **跨进程 `pidfd_getfd` 的 socket 句柄如实 `-EOPNOTSUPP`**：本层网络句柄
   （`LX_FD_SOCKET`）的连通/就绪状态绑在单个进程状态里，复制到另一个进程后两份
   状态无法共享同一个对端，所以跨进程复制 socket 一律 `-EOPNOTSUPP`（不是
   `-ENOSYS`——号在、是本内核没有能跨进程共享的 socket 对象）；同进程（自己）
   复制仍按 `dup` 语义正常成功。
8. **单进程档 `pidfd_open` 不判外部 pid 存活**：`ARKRTOS_USE_LINUX_FORK != 1` 时
   没有独立进程表可查，非自身的 pid 无从判定「在不在」，故如实建句柄、不臆造
   `-ESRCH`；真正该报 `-ESRCH` 的时机交给消费者（`process_madvise`/`process_mrelease`
   按任务表状态表态）。FORK 档才按任务 `status == INVALID` 严格判 `-ESRCH`。这与
   Linux「开句柄时目标不存在即 ESRCH」在 FORK 档一致，单进程档是「无进程表」的
   诚实降级。
9. **`lx_pidfd_gone` 只判目标在不在，不做句柄合法性预检**：调用方
   （`lx_pidfd_lookup` / `sel_rd_ready`）已保证传入的是合法且已用的槽，故该函数不
   再重复校验 `oi` 范围/`used`——等价于把这些防御性分支上移到唯一入口，读数一致。
10. **QEMU 层 `[pidfd]` 正向路径本批未加（诚实边界）**：pidfd 实现全在
    `arkrtos_linux_abi.c`（架构无关），宿主 FORK 档已覆盖与此完全相同的内核代码
    路径（含 `generation` 比对、跨进程 getfd 真复制、dumpable EPERM）。
    `linux_fork.c` 是用户 WIP 且 `fork_gate.py` 十档 check 计数
    （79/84/92/179/199/210/226/274/310/322）极敏感，本批不改动，pidfd 的 QEMU 正向
    段延后到后续批——不影响内核代码路径的覆盖，只是少一层 QEMU 现场锚点。

## 4. 交付物与门禁

| 项 | 内容 |
|----|------|
| 代码 | `kernelsrc/src/arkrtos_linux_abi.c`（pidfd 三号 + waitid P_PIDFD + 就绪判定 + reset） |
| 宿主用例 | `kernelsrc/tests/test_linux_abi_host.c` 新增 `t_t27`（七档都要跑到新分支） |
| QEMU 夹具 | `example/qemu_loongarch64/elf/linux_fork.c` 新增 `[pidfd]` 段（前缀独立，条数独立常量） |
| 门禁锚点 | `tools/fork_gate.py`（`[pidfd]` 逐行锚点 + 坏样本）、`tools/linux_abi_gate.py`（沿用既有 14 checks） |
| 覆盖率 | `arkrtos_linux_abi` 行覆盖并集 ≥ 97.60%（只许上提），不 `--update` |
| 文档 | 本文 + 路线图 §3.2 边界行 + §4 里程碑行 |
| 收尾 | 逐文件 `git add` → `commit` → `push origin master`；全量 `ci_gate --jobs 1` 143 passed / 0 failed / 0 skipped |

## 5. 本批不做（并写明为什么）

- `clone3` 的 `CLONE_PIDFD`：序号已登记为「如实 `-EINVAL`」（§3.2 T? 「clone3 没有
  pidfd 与 clone 的联动」）。要做它得先让 `clone3` 在 fork 路径上返回一个已绑定
  的 pidfd，属于 clone 语义改造，与本批「pidfd 自身语义」可分离，留作后续批。
- `PIDFD_THREAD` / `PIDFD_SIGNAL_THREAD`：需要线程组信号语义，本层没有。
- `pidfd` 的文件描述符信息读取（`/proc/self/fdinfo` 里的 `Pid:`/`NSpid:`）：
  经 procfs 暴露，属 procfs 批次。
