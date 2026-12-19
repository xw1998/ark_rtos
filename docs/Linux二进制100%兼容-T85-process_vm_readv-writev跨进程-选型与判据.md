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

- 生产（`kernelsrc/src/arkrtos_linux_abi.c`）：`lx_process_vm` 判序改为 flags → iov 数范围（`<0` 或 `>1024` → `-EINVAL`）→ 任一方 0 早退返回 0 → pid 判定；FORK 档（`ARKRTOS_USE_LINUX_FORK == 1`）非自身目标按 `arkrtos_task_table[pid-1].status != ARKRTOS_TASK_INVALID` + `lx_proc_find(pid) >= 0` 判存活（`-ESRCH`）、目标 `dumpable == 0` → `-EPERM`，取目标任务指针与 `arkrtos_paging_space_of()`；新增 `lx_pvm_xcopy`，每块 `LX_IO_CHUNK = 128` 字节在 `ARKRTOS_ENTER_CRITICAL()`/`ARKRTOS_EXIT_CRITICAL()` 内完成 `prev = arkrtos_paging_space_current()` → `arkrtos_paging_space_activate(space)` → 单块 `arkrtos_copy_from_user_task()`/`arkrtos_copy_to_user_task()` → 恢复 `prev`，失败按 `total > 0 ? total : -EFAULT` 返回；非 FORK 档保持 `pid != self → -ESRCH` 逐位不变。
- 测试（`kernelsrc/tests/test_linux_abi_host.c`）：新增 `t_t85` 及子函数（`t85_reset_sim`/`t85_child`/`t85_a_order`/`t85_b_self`/`t85_c_cross_rw`/`t85_d_dumpable`/`t85_e_fail`，`#if (ARKRTOS_USE_LINUX_FORK == 1)` 守卫，`main` 在 `t_t84(&c);` 后接线 `t_t85(&c);`），以「每空间独立后备窗口 + activate/恢复记账」宿主分页桩验证 §2 判据 1–8；`t85_e_fail` 末尾补 readv 本地 iovec 越窗 `-EFAULT`（断言 `activate` 次数与当前空间恢复）与两段本地 iovec 部分成功（首段落到本地缓冲、返回 4、`activate` 次数 2、当前空间恢复）两条下游失败路径。
- T84 可达分支补测（同批统一补齐）：新增 `t84_m_extra(c)`（位于 `#if (ARKRTOS_USE_LINUX_SOCKET == 1)` 守卫内、`t_t84` 接线），覆盖 M1（DGRAM sendto STREAM 目标 `-EPROTOTYPE`、坏用户缓冲 `-EFAULT`、坏 `optval`/`optlen` `-EFAULT`、未监听 STREAM accept `-EINVAL`）、M2（DGRAM 关闭后 `-ECONNREFUSED`）、M3（pending 队列 4 满后非阻塞 connect `-EAGAIN`）、M4（sendmsg/recvmsg 的 msg_name 发送与来源地址回写、已连接 sendmsg、未连接无 name `-ENOTCONN`、非空 control `-EOPNOTSUPP`、坏 msg_name/iovec 表/基址 `-EFAULT`、满队列 `T_MSG_DONTWAIT` `-EAGAIN`、阻塞满队列 `ck_pending` 重放、挂起信号 `-EINTR` 且不睡眠）。
- 宿主八档结果（全部 exit=0、0 failed、0 告警）：default **12502** / socket **20142** / 64 **19584** / combo **20597** / fork **13443** / sigio **12502** / sigio_socket **20330** / sigio_64 **19772** checks（T83 后为 default 12502 / socket 19299 / 64 18741 / combo 19754 / fork 13351 / sigio 12502 / sigio_socket 19487 / sigio_64 18929；socket 系各档 +843、fork +92、combo +843，来自 `t84_m_extra` 与 T85 readv 新断言）。

### 4.2 门禁与覆盖率

- `linux_abi_gate.py`：14 passed / 0 failed（LINUX-ABI-GATE OK）。
- `warn_gate.py`：322 TU 零告警（WARN-GATE OK）；本轮 `arkrtos_linux_abi_reset` 内层 9 处、`lx_pselect6`/`lx_userfaultfd`/`lx_semctl` 三处块内 `k` 声明的 `-Wshadow` 已清理，`t85_sim_copy` 读方向改为 union 消除 `-Wcast-qual`。
- `icount_stack_gate.py`：10 passed / 0 failed（ICOUNT-STACK-GATE OK）。
- `coverage_gate.py --jobs 8`：OK（83 个模块均不低于基线，`arkrtos_linux_abi` 显示 97.88%；基线 97.60 不变、未 `--update`、未改 `tools/coverage_gate.py`）。
- 13 档并集（`collect_t78_cov.py` + `analyze_t78_cov.py`，12 有效档 + linuxabi 合并）：**97.8760%**（21750/22222，未覆盖 **472** 行，源文件 52117 行）；对照 T83 的 97.8788%（21087/21544，未覆盖 457）：T84/T85 新增可执行行 678 行，其中 16 行结构性不可达（全为 T84 守卫/记账行，§4.3），T85 新增行 0 未覆盖；T84/T85 补测共覆盖 34 行（506→472）。剩余 472 = T82 判据 §4.3 的 446 行平移 + T83 判据 §4.3 的 10 行平移 + 本批 T84 新增 16 行。
- 全量 `ci_gate.py --jobs 8 --timeout 2400`：142 passed / 1 failed / 0 skipped（仅 `api-doc` 失败：17 个用户 WIP 导致 `docs/api/Ark RTOS API参考.md` stale，既有预期失败不提交；其余 142 项含 `linux-abi-host`/`warn-clean`/`coverage-host`/`icount-stack`/`doc-index` 全过）

### 4.3 本批新增未覆盖行清单与结构性证据

T84 新增代码剩余未覆盖 16 行（行号以当前 `kernelsrc/src/arkrtos_linux_abi.c` 为准）；T85 新增代码无未覆盖行：

| 行号 | 代码 | 结构性不可达证据 |
|------|------|------------------|
| 6776 | `lx_unx_sa_in` 自动命名 `for(;;)` 的 `{` | gcov 行表把循环起始花括号记成独立行，该循环本身已执行（`alen==2` 自动抽象名用例覆盖循环体），花括号行非真实分支。 |
| 6903–6904 | `lx_unx_dgram_send` `sp >= LX_SP_MAX || used == 0` → `-EBADF` | 调用方（`lx_sp_sendmsg_f`/`lx_sp_write_f` 的 `LX_FD_UNIX` 分支）已校验 `sp` 与 `s_sp[sp].used`，fd 存活期间对象槽不释放，无到达路径。 |
| 6928–6929 | `lx_unx_dgram_send` 目标 `tpi` 无效 → `-ECONNREFUSED` | 正常 DGRAM 创建即由 `lx_sp_new` 建好端点的读管道；只有未绑定/已关闭目标走 `-ECONNREFUSED`（测试已覆盖），已绑定目标的 `tpi` 在对象存活期间恒有效。 |
| 7044–7045, 7047 | `lx_unx_fd_op` switch `default: break;` 与末尾 `return -EINVAL` | `op` 取值只有 0..6，全部有 `case` 分支，default 不可达。 |
| 7104–7105 | `lx_sp_read_f` 读管道 `rpi` 无效 → `-EBADF` | `sp`/`ep` 来自 fd 表且端点存活，`lx_sp_new`/`lx_sp_create` 恒建立双方向管道，fd 表不变式不可破坏。 |
| 12022 | `lx_unx_socket_create` `lx_fd_bind_ofd` 失败 → `-ENFILE` | 本层 fd 上限 8，第 9 个 socket 在 fd 分配处先 `-EMFILE`，OFD 池不可耗尽。 |
| 12136 | `lx_unx_bind` 末尾 `-ENOTSOCK` | 分派层只把 AF_UNIX/UNIX socket 送到该函数，非 socket 不可达。 |
| 12167 | `lx_unx_listen` 末尾 `-ENOTSOCK` | 同上，分派层保证 fd 为 UNIX socket 或 SOCKPAIR。 |
| 12214 | `lx_unx_accept` `lx_fd_bind_ofd` 失败 → `-ENFILE` | 同 12022：fd 上限 8 先 `-EMFILE`，OFD 池不变式。 |
| 12356 | `lx_unx_connect` 末尾 `-ENOTSOCK` | 同 12136，分派层保证类型。 |

其余 456 行不属本批新增：沿用 T82 判据 §4.3（446 行）与 T83 判据 §4.3（10 行）清单随行号平移，逐行证据见对应文档；T79/T80 清单进一步经文档引用链覆盖。

### 4.4 与 WSL 差异/订正

- **权限模型**：WSL 6.18 按 `ptrace_may_access()` 判 uid/gid/capability；本层只有 `dumpable == 0 → -EPERM`（与 `pidfd_getfd` 同口径），其余允许，不声称全量 ptrace 判定（§1.2 边界 2）。
- **存活与代次**：本层按任务表 `status` + `lx_proc_find` 判存活，不比对 pid 代次（`process_vm_*` 天然无代次）；已退出/未绑定进程槽 → `-ESRCH` 与 WSL 一致。
- **宿主桩口径**：跨空间由「每空间一份独立后备窗口」模拟，验证调用路径、判序、权限、空间切换与恢复，不是硬件 TLB/页表隔离的实测（§1.2 边界 7）。
- **非分页档**：`ARKRTOS_USE_PAGING != 1` 时跨空间拷贝接口为返回 -1 的宏，非自身目标如实 `-EFAULT`（§1.2 边界 6）。
