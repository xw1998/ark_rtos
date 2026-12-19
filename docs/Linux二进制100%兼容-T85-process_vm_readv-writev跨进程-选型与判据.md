# T85：process_vm_readv/writev 跨进程（FORK 档，选型与判据，起批前冻结）

日期：2026-12-19　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按路线图 §3.2，把 `process_vm_readv(270)`/`process_vm_writev(271)` 从「只接受 pid == 当前任务」扩展到 **FORK 档真跨进程**：在参数判序（flags → iov 数范围 → 任一方 0 早退返回 0）之后，对非自身目标按任务表存活/进程槽绑定/`dumpable` 权限判定（不存在/未绑定/已退出 → `-ESRCH`，`dumpable=0` → `-EPERM`），逐块经 `arkrtos_paging_space_activate()` + `arkrtos_copy_from_user_task()/arkrtos_copy_to_user_task()` 在临界区内切到目标地址空间搬运并恢复原空间，拷贝失败如实 `-EFAULT` 或已搬运字节数；非 FORK 档保持「pid != self → `-ESRCH`」的既有逐位行为。语义依据 WSL2 Ubuntu 24.04（6.18.58.1-microsoft-standard-WSL2）探针实测；不伪造跨空间读取。

## 1. 选型

### 1.1 逐条选型依据（WSL 6.18 探针实测）

- **参数判序**：`flags != 0` → `-EINVAL(22)`（即使两个 iov 数都是 0）；`lcnt/rcnt < 0` 或 `> 1024`（IOV_MAX）→ `-EINVAL`（`lcnt=1025, rcnt=1` 实测 `-EINVAL`）；`lcnt == 0` 或 `rcnt == 0` → 返回 0，且**优先于 pid 查找**（`badpid + lcnt=0 + rcnt=0` 实测返回 0；`self + 任一方 0` 返回 0）。
- **pid**：`pid=0` → `-ESRCH(3)`（不是自己！）；`pid=-1` → `-ESRCH`；`pid=self` → 成功；不存在 pid → `-ESRCH`。
- **跨进程**：fork 出子进程后，`process_vm_readv(child)` 读到子进程内存内容；`process_vm_writev(child)` 成功写入子进程内存并可由子进程读回；子进程被 SIGKILL + wait 后再调用 → `-ESRCH`。
- **坏指针/越界**：坏 lvec/rvec 指针 → `-EFAULT(14)`；本地或远端内存地址越界/非法 → `-EFAULT`；`nullremote`/`nulllocal` → `-EFAULT`。
- **返回**：部分成功返回已搬运字节数，完全不成功返回 `-EFAULT`。

### 1.2 诚实边界

1. **仅 FORK 档真跨空间**：`ARKRTOS_USE_LINUX_FORK == 1` 且分页档下，非自身 pid 才走「切目标地址空间 + `arkrtos_copy_*_user_task`」真跨空间路径；非 FORK 档保持 `pid != self → -ESRCH`（本层只有一个地址空间，单进程档没有第二个可访问的进程上下文）。
2. **权限模型只有 `dumpable`**：没有完整 ptrace 凭据/uid/capability 模型；与 `pidfd_getfd`（T27）同口径——目标 `dumpable == 0` 且不是自己 → `-EPERM(1)`；`dumpable` 默认 1。不声称具备 Linux 的 `ptrace_may_access()` 全量判定。
3. **目标存活判定**：FORK 档按 `arkrtos_task_table[pid-1]` 的 `status != ARKRTOS_TASK_INVALID` 与 `lx_proc_find(pid) >= 0`（该任务已绑定进程槽）判定；未注册/已退出/从未进入 Linux ABI（有任务无进程槽）→ `-ESRCH`。`process_vm_*` 不像 pidfd 那样携带代次，不做代次比对。自身 pid 不查任务表状态，保持既有用例（任务表可为默认 INVALID 的宿主夹具）不回归。
4. **临界区内切空间**：每块（`LX_IO_CHUNK = 128` 字节）在 `ARKRTOS_ENTER_CRITICAL()`/`ARKRTOS_EXIT_CRITICAL()` 内完成「`prev = arkrtos_paging_space_current()` → `arkrtos_paging_space_activate(target_space)` → 单块拷贝 → `arkrtos_paging_space_activate(prev)`」，仿 `arkrtos_elf.c` 的 `elf_copy_to_window`，不长时间关中断；`activate(target)` 失败时一个字节都不搬，返回 `-EFAULT`（或已搬运字节数）。恢复 `prev` 失败在真实端口上不可达（`prev` 来自 `current()`），照 `arkrtos_elf.c` 同口径忽略返回值。
5. **目标窗口判定交给分页层**：目标任务 `is_priv != 0`（内核任务无用户窗口）或窗口记录非法 → `arkrtos_copy_*_user_task` 返回负值，本层如实 `-EFAULT`；写方向只允许落在目标数据窗口（ram），写目标代码窗口（rom）被分页层拒绝 → `-EFAULT`。**不**把别人帧里的代码段当可写数据。
6. **分页不可用档**：`ARKRTOS_USE_PAGING != 1` 时 `arkrtos_copy_*_user_task`/`arkrtos_paging_space_activate` 在头文件里是返回 -1 的宏，非自身目标即使任务与进程槽都存在，跨空间拷贝也如实 `-EFAULT`，不假装成功。
7. **宿主验证口径**：宿主 FORK 档以「每空间一份独立后备窗口 + 记录 activate/恢复 + 独立于 `g_user` 的目标窗口内容」模拟分页空间（`arkrtos_paging_space_activate`/`current`/`copy_*_user_task`/`space_of` 宿主桩），验证的是调用路径、判序、权限、空间切换与恢复、内容落到目标空间且不污染当前窗口；**不是**硬件 TLB/页表隔离的实测，硬件隔离由分页层与端口负责（文档如实说明）。
8. **块大小与部分成功**：沿用 `LX_IO_CHUNK = 128` 分块与既有 iov 配对循环；某块失败时返回已搬运的 `total`（>0）否则 `-EFAULT`；已搬运字节不回滚（与 Linux 一致）。

## 2. 判据（正向 + 反假绿）

1. **判序**：`flags != 0` → `-EINVAL`（含 `lcnt=0, rcnt=0`）；`lcnt/rcnt < 0` 或 `> 1024` → `-EINVAL`；`lcnt == 0` 或 `rcnt == 0` → 返回 0 且不访问用户 iovec、不查 pid（`pid=0`/不存在 pid + 任一方 0 → 0）。
2. **pid 错误面**：`pid=0`、`pid=-1`、`pid > ARKRTOS_TASK_MAX_NUM`、任务槽 INVALID（已退出）、任务槽存在但从未绑定进程槽 → `-ESRCH`；非 FORK 档 `pid != self` 仍 `-ESRCH` 不回归。
3. **自身路径不回归**：self 的 readv/writev、分段、300 字节分块、本地/远端越窗 `-EFAULT`、坏 iovec 指针 `-EFAULT` 全部保持既有结果。
4. **权限**：FORK 档目标 `dumpable=0` 且非自身 → `-EPERM`；目标 `dumpable=1` 允许；自身 `dumpable=0` 仍允许读写自己；目标 `dumpable=0` 时负例不搬运任何字节、不改目标空间。
5. **跨进程真读写（FORK 档）**：clone 活儿子 + 绑定进程槽，父进程 `process_vm_readv(child)` 读到子进程空间窗口里的字节（来源为子进程空间后备，不是父的 `g_user`）；`process_vm_writev(child)` 把父本地字节写入子进程空间窗口并可读回一致；同时断言父 `g_user` 未被写给子进程的数据污染；空间切换次数与结束后 `arkrtos_paging_space_current()` 恢复为调用前的空间。
6. **失败面与部分成功**：目标地址落在目标窗口外 → `-EFAULT`；多段/多块中后段越界 → 返回已搬运字节数（部分成功）且已搬运部分保留在目标空间；写目标代码窗口（rom）→ `-EFAULT` 且目标窗口与当前窗口内容不变；`activate(target)` 失败 → `-EFAULT` 且零字节搬运、不调用 `copy_*_user_task`；坏本地/远端 iovec 指针 → `-EFAULT`。
7. **iov 配对**：多段本地 iovec + 单段远端（或反之）跨进程搬运字节数与内容正确，按 128 字节分块。
8. **反假绿**：每个跨进程成功用例同时断言目标空间内容（真被写入/被读出）与当前空间内容（未被误写）以及 `activate` 调用记录（切到目标空间并恢复）；失败用例断言目标空间内容未变、`g_user` 未变；不把单空间平坦内存包装成「已隔离」。
9. **不造假与最小改动 / 构建门禁 / 文档**：只改 `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` 与文档；不动 `tools/coverage_gate.py` 与基线、禁 `--update`；不碰 17 个用户 WIP；八档宿主 0 failed、0 告警；三门禁 + 13 档覆盖率并集 + 全量 `ci_gate.py --jobs 8 --timeout 2400` 在 T84–T85 全部功能完成后统一跑；判据文档（CRLF）+ README（LF）+ 路线图/已知限制/§4 回填；逐文件 `git add`、一次提交推送 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_process_vm` 判序调整（flags → iov 数范围 → 任一方 0 早退返回 0 → pid 判定）；FORK 档非自身目标按任务表存活 + `lx_proc_find` + `dumpable` 判定（`-ESRCH`/`-EPERM`），取目标任务指针与 `arkrtos_paging_space_of()`，每块在临界区内 `activate(target)` → `arkrtos_copy_from_user_task()/arkrtos_copy_to_user_task()` → `activate(prev)`，失败按 `total > 0 ? total : -EFAULT` 返回；非 FORK 档保持 `pid != self → -ESRCH`。
- `kernelsrc/tests/test_linux_abi_host.c`：FORK 档补分页空间桩（`arkrtos_paging_space_current`/`arkrtos_paging_space_activate`/`arkrtos_copy_from_user_task`/`arkrtos_copy_to_user_task`，每空间独立后备窗口、窗口范围/写方向判定、activate 记账；`arkrtos_paging_space_of` 支持按任务空间映射且保持旧 `g_space_of_val` 口径）；新增 `t_t85` 及子函数（`#if (ARKRTOS_USE_LINUX_FORK == 1)` 守卫，非 FORK 档空实现且 0 告警；`main` 在 `t_t84(&c);` 后接线 `t_t85(&c);`），覆盖 §2 判据 1–8。
- 路线图 `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`、本判据文档 §4 回填（待统一门禁后填读数）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现与测试落地

（待实现后回填）

### 4.2 结构性不可达候选（待统一覆盖率重跑核对）

（待实现后回填）
