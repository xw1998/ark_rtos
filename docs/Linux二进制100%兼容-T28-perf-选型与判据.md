# T28：perf_event_open 软件事件受限真实现（选型与判据，起批前冻结）

> 用途：先把「这一批改哪几个号、改成什么样、怎么算过」钉死，再动手写代码。
> 判据冻结后不许因为跑出来不好看而放宽；读数出来之后只允许往上提基线。

## 1. 选型：为什么是 perf_event_open(241)

号表已经是 353 个 `LX_SYS_*` 全定义：327 条进分发表、31 条在 `s_lx_unsup`
表态表里如实回 `-EPERM`/`-ENOSYS`。这一批不是补号，是**在「仍回错误码的
那 31 条」里挑唯一「本层机制已经够、能做成真实现而不是表态」的那一个**。

先把剩下 31 条逐类过一遍，说明为什么大多数只能保持表态、而 `perf_event_open`
是例外：

| 类别 | 号 | 为什么保持表态 / 为什么能做 |
|------|----|------------------------------|
| 特权/系统管理（14 号，当前 `-EPERM`） | `umount2`(39)/`mount`(40)/`pivot_root`(41)/`chroot`(51)/`vhangup`(58)/`acct`(89)/`kexec_load`(104)/`init_module`(105)/`delete_module`(106)/`reboot`(142)/`swapon`(224)/`swapoff`(225)/`finit_module`(273)/`kexec_file_load`(294) | Linux 这 14 个号的**第一条就是能力检查**（`may_mount()`/`capable(CAP_SYS_MODULE/CAP_SYS_BOOT/CAP_SYS_ADMIN/CAP_SYS_ACCT/CAP_SYS_TTY_CONFIG)`），本层 `capget` 全 0 → 能力检查失败 → `-EPERM` **就是正确答复**，不是「没做」。参数级的 `-EINVAL` 都排在能力检查之后，改反射顺序反倒是错。不改。 |
| 硬件 PMU | `perf_event_open`(241) 的 `PERF_TYPE_HARDWARE/HW_CACHE/RAW` 面 | 本层无 PMU 计数器寄存器访问 → 硬件事件面如实 `-EOPNOTSUPP`，**不伪造硬件计数**。 |
| 缺缺页/停止/审计/FS 通知子系统 | `userfaultfd`(282)/`ptrace`(117)/`fanotify_init`(262)/`fanotify_mark`(263) | 各缺一个内核机制（缺页上呼通路 / 进程停止与单步机器 / 常驻 FS 通知源）。Linux 在子系统未编进内核时对自己的答复就是 `-ENOSYS`，我们按「未编」这一档表态。不改。 |
| 未编进内核的架构特性 | `pkey_mprotect/alloc/free`(288/289/290)/`landlock_*`(444/445/446) | LoongArch `arch/loongarch/Kconfig` 无 `ARCH_HAS_PKEYS`，这三个号落回 `sys_ni_syscall`；`security/landlock` 整目录不编、本层无 LSM。子系统未编时 Linux 自己就回 `-ENOSYS`。不改。 |
| 架构 ni / 失效号 | `nfsservctl`(42)/`arch_specific_syscall`(244) | asm-generic 里就是 `sys_ni_syscall`，`-ENOSYS` 与 Linux 一致。不改。 |

**结论**：`perf_event_open`(241) 是剩下 31 条里**唯一**满足「Linux 第一判不是
能力门 + 本层已有兑现它的底层机制」的号——一次 `perf_event_open` 对**自身进程**
（`pid == 0`）、只开**软件事件**（`PERF_TYPE_SOFTWARE`）、且 `exclude_kernel`
时，Linux 全程不需要任何特权；而软件事件里的 `CPU_CLOCK`/`TASK_CLOCK` 可以由
本层现成的单调时钟（`lx_clock_gettime` 背后的同一时钟源）**真兑现**，
`SW_DUMMY` 在 Linux 里本就是「一直 0」的真语义。所以这一批选它，做成
**受限真实现**——与 T26 `memfd_secret` 同一档：真能兑现的语义全兑现，兑现
不了的如实 `-EOPNOTSUPP`，绝不返回假计数。

### 1.1 诚实边界（先说清楚不做什么，全部进 §3.2 与本文 §3）

1. **无硬件 PMU**：`PERF_TYPE_HARDWARE`/`HW_CACHE`/`RAW`/`TRACEPOINT`/`BREAKPOINT`
   一律 `-EOPNOTSUPP`——本层读不到 PMU，编一个数就是假读数。
2. **无采样**：`sample_period != 0` 或 `sample_type != 0` → `-EOPNOTSUPP`；
   不建 mmap 数据环、不产生采样记录。
3. **无组 / 无继承 / 无 per-cpu**：`group_fd != -1` → `-EOPNOTSUPP`（不做事件组）；
   `pid` 只认 `0`（自身）与等于自身的正 pid，其它 `-ESRCH`/`-EINVAL`；
   `cpu` 只认 `-1`（不绑核），其余 `-EINVAL`。
4. **软件计数只兑现三种**：`PERF_COUNT_SW_CPU_CLOCK`(0)、`PERF_COUNT_SW_TASK_CLOCK`(1)
   真读单调时钟；`PERF_COUNT_SW_DUMMY`(9) 恒 0（Linux 同义）。`PAGE_FAULTS`/
   `PAGE_FAULTS_MINOR`/`PAGE_FAULTS_MAJOR`/`CONTEXT_SWITCHES`/`CPU_MIGRATIONS`/
   `ALIGNMENT_FAULTS`/`EMULATION_FAULTS` 本层**没有记账源** → `-EOPNOTSUPP`，
   **不返回 0 冒充「零次发生」**。
5. **`TASK_CLOCK` 是近似**：本层没有逐任务精确 CPU 时间账，用「自 enable 起的
   单调时钟经过量」近似；这条写进 §3.2，不声称等于内核 `task_cputime`。

选它而不是别的号，还因为它**没有新底层依赖、不动端口、不动用户 WIP**：新 fd 种类、
对象池、ioctl/read/reset 全部落在 `arkrtos_linux_abi.c` 一层里，可裁剪、可机械判死。

### 1.2 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`
  - 新 fd 种类 `LX_FD_PERF`（接在 `LX_FD_SECMEM=18` 之后 = 19）
  - 对象池 `s_perf[LX_PERF_MAX]` + reset 清理（仿 `s_secmem[]`）
  - `lx_read_body()` 的 kind 分派新增 `case LX_FD_PERF`
  - `lx_ioctl()` 新增 `PERF_EVENT_IOC_*` 分支（按 kind 判别）
  - refcount：`lx_fd_ref_add`/`lx_fd_ref_drop` 新增 `case LX_FD_PERF`
  - 分发表 `case LX_SYS_PERF_EVENT_OPEN:`（号 241）
  - `s_lx_unsup[]` 删 `{241u, -LX_ENOSYS}` 一行

## 2. 判据（起批前冻结，逐条可机械判定）

编号 C1–C13。「过」的定义是：`tools/linux_abi_gate.py`、`tools/coverage_gate.py`
与全量 `ci_gate` 全绿，且 §2.2 的坏样本全部被判红。

### 2.1 正向判据

- **C1 attr 拷贝**：`attr` 空指针或 `size < 64`（`PERF_ATTR_SIZE_VER0`）→ `-EINVAL`；
  `size > 128` 或 `size` 内尾部（我们解析不到的字段）非 0 → `-E2BIG`
  （不静默丢掉用户设的位）。`size` 在 `[64,128]` 内按 32 位字长拷入内核静态缓冲。
- **C2 pid/cpu 判序**：`pid` 为自身（`0` 或 `== getpid` 且任务存在）通过；`pid < 0`
  且 `!= -1` → `-EINVAL`；`pid > 0` 且不指向自身 → `-ESRCH`（本层不做跨进程
  attach）；`cpu` 只认 `-1`，其余 `-EINVAL`。
- **C3 type 分派**：`PERF_TYPE_SOFTWARE`(1) 进入软件事件；`PERF_TYPE_HARDWARE`(0)/
  `HW_CACHE`(3)/`RAW`(4)/`TRACEPOINT`(2)/`BREAKPOINT`(5) → `-EOPNOTSUPP`；
  其它未知 type → `-EINVAL`。判 type 在判 config 之前。
- **C4 config 白名单**：`SW_CPU_CLOCK`(0)/`SW_TASK_CLOCK`(1)/`SW_DUMMY`(9) 接受；
  其余 `SW_*` → `-EOPNOTSUPP`；未知 config → `-EINVAL`。判 config 在采样面判据之前。
- **C5 采样面**：`sample_period != 0` 或 `sample_type != 0` → `-EOPNOTSUPP`。
- **C6 group_fd 面**：`group_fd != -1` → `-EOPNOTSUPP`（不做事件组），
  在其它合法之后、建对象之前判。
- **C7 read_format 白名单**：`0`、`TOTAL_TIME_ENABLED`(1)、`TOTAL_TIME_RUNNING`(2)、
  或二者按位或，接受；含 `ID`(4)/`GROUP`(8)/`LOST`(16) 等其它位 → `-EOPNOTSUPP`。
- **C8 创建成功语义**：合法入参返回**非负 fd**，fd 种类 `LX_FD_PERF`，
  `disabled` 位决定初态（置位=未启动、清零=立即启动）；对象池满 → `-ENFILE`。
- **C9 read 语义**：`read(fd, buf, n)` 写出计数：基本格式 `u64 value`（8B）；
  带 `TOTAL_TIME_ENABLED` 再写 `u64 enabled`；带 `TOTAL_TIME_RUNNING` 再写
  `u64 running`（本层 running==enabled，无被抢占调度）。`n` 小于应写字节 →
  `-EINVAL`（Linux 同，read 次数结构长度必须够）。返回写入字节数。
  `CPU_CLOCK`/`TASK_CLOCK` 的 value 随真实经过时间增长（两次 read 之间的差
  必须为正且与墙钟量级一致，见 §2.2 B1）；`SW_DUMMY` 的 value 恒 0。
- **C10 ioctl 面**：`PERF_EVENT_IOC_ENABLE`/`DISABLE`/`RESET`/`REFRESH` 改变运行
  状态（DISABLE 后 value 冻结、ENABLE 后恢复增长、RESET 把累计清零并重锚时刻）；
  `PERF_EVENT_IOC_PERIOD` 接受 u64 period（本实现只记忆、不改变软件计数语义，
  因为软件事件不按 period 溢出）；`PERF_EVENT_IOC_ID` 写回对象 id（`u64*`，
  坏指针 `-EFAULT`）；未知 cmd → `-ENOTTY`。
- **C11 fd 生命周期**：`dup(perf_fd)` 共用同一对象（引用计数 +1），关其中一个
  不影响读数；最后一个 fd 关掉才回收槽（下一张开得进同一槽）。
- **C12 reset 清池**：`arkrtos_linux_abi_reset()` 把 `s_perf[]` 全清（跨镜像不串味）。
- **C13 卸载面**：`close` 后再 `read`/`ioctl` 该 fd → `-EBADF`；对普通文件 fd
  发 `PERF_EVENT_IOC_*` → `-ENOTTY`（不是 perf fd 就回 ENOTTY）。

### 2.2 反假绿（坏样本必须被判红）

- **B1 时钟造假**：把 `CPU_CLOCK` 的 value 写成常数 0 或常量 → 坏样本判红
  （判据：两次 read 间隔 ≥ 1ms，value 差值必须 > 0）。
- **B2 硬件面假成功**：`PERF_TYPE_HARDWARE` 若返回 fd 而非 `-EOPNOTSUPP` → 判红。
- **B3 计数冒充**：`SW_PAGE_FAULTS` 若返回 fd（而本层无记账源）→ 判红。
- **B4 DISABLE 不生效**：DISABLE 后 value 仍增长 → 判红。
- **B5 reset 泄漏**：reset 后 `s_perf[]` 槽仍 used → 判红（对象池计数非 0）。

## 3. 实现要点（边界照 §1.1，不改判据）

- 新 fd 种类 `LX_FD_PERF = 19`；对象结构 `lx_perf_t{ used, refs, type, config,
  read_format, disabled, anchor_ns, accum_ns, enabled_ns, period, id, seq }`。
- 时钟取 `lx_perf_now_ns()`：复用本层单调时钟源（与 `clock_gettime(CLOCK_MONOTONIC)` 同源）。
- value 计算：`enabled` 时 `accum_ns + (now - anchor)`；`disabled` 时 `accum_ns`。
  DISABLE 时把 `(now - anchor)` 累加进 `accum_ns` 并置 disabled；ENABLE 时重锚。
- `read` 结构按 `read_format` 拼字节，先整段写进内核静态 24B buf 再一次性
  `copy_to_user`（一次用户拷贝，部分失败即 `-EFAULT` 不留半截）。
- attr 解析：`arkrtos_copy_from_user` 拷 `min(size,128)` 字节进 128B 静态缓冲，
  再在缓冲上按偏移读字段（从不直接解引用用户指针）。
- 对象 id：`((槽+1) << 16) | seq`，供 `PERF_EVENT_IOC_ID`。

## 4. 交付物与门禁

- `kernelsrc/src/arkrtos_linux_abi.c`：perf_event_open 受限真实现 + fd/池/ioctl/read/reset。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t28` 覆盖 C1–C13 正反向。
- `tools/coverage_gate.py`：`arkrtos_linux_abi` 行覆盖并集 **≥97.60%（不 `--update`）**。
- `tools/linux_abi_gate.py`：14 passed（`linux_abi_gate` 号表/表态对账）。
- `tools/ci_gate.py`：全量 **143 passed / 0 failed / 0 skipped**。
- `docs/`：本文 + 路线图 §3.2/§4 更新 + `docs/README.md`/`README.en.md` 两处索引。

## 5. 本批不做（保持表态，理由见 §1 表）

特权族 14 号（`-EPERM` 是能力检查的正确答复）、`userfaultfd`/`ptrace`/`fanotify_*`/
`pkey_*`/`landlock_*`/`nfsservctl`/`arch_specific_syscall`（缺子系统或架构未编，
Linux 自己回 `-ENOSYS`）、`perf` 的硬件/采样/组/继承面（`-EOPNOTSUPP`）。

## 6. 后续订正（T92）

本节只记录后续批次对旧口径的订正，不改上方冻结判据数值。

- **C6 `group_fd` 面**：T91 起支持事件组（`group_fd` 指向 leader 的 PERF fd；非 PERF/已关 fd `-EBADF`、指向成员 `-EINVAL`）；T92 起 leader 的 `ENABLE`/`DISABLE`/`RESET` 传播到成员（`RESET` 只清 leader 自身累计，原本 `disabled=1` 的成员仍需自行 `ENABLE`）。
- **C7 `read_format` 白名单**：T91 追加 `PERF_FORMAT_GROUP`(8)；T92 追加 `PERF_FORMAT_ID`(4) 与 `PERF_FORMAT_LOST`(16)，现支持 `TE|TR|ID|GROUP|LOST`（0x1F），其余位仍 `-EOPNOTSUPP`。单事件读按本 fd 格式追加 `[value][TE?][TR?][id?][lost=0?]`；带 `GROUP` 位读整组 `[nr][TE?][TR?]` + leader 先各 `[value][ID?][LOST?]`。
- **C9 `read` 语义**：缓冲小于应写字节数（`want < n`）自 T91 起由 `-EINVAL` 改为 `-ENOSPC`（判序：先算结构长度 `want < n → -ENOSPC`，再 `ua == 0 → -EFAULT`，再拷贝失败 `-EFAULT`）。
