# T77：ptrace(117) 控制面受限真实现：TRACEME/ATTACH/SEIZE/INTERRUPT/CONT/SYSCALL/DETACH/KILL/SETOPTIONS + wait4 停点上报（选型与判据，起批前冻结）

日期：2026-12-18　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

路线图 §3.2 / §7「不做」清单的 `ptrace`(117) 此前整号 `-ENOSYS`（T30 口径订正为「能力缺口」而非 Linux 同义答复）。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t77_probe.c`/`t77_probe2.c` 实测，
做成**控制面受限真实现**（仅在 `ARKRTOS_USE_LINUX_FORK == 1` 档编入，其余七档保留 `{117u,-LX_ENOSYS}` 表态表行）：
`TRACEME`/`ATTACH`/`SEIZE`/`INTERRUPT`/`CONT`/`SYSCALL`/`DETACH`/`KILL`/`SETOPTIONS` 真状态机，停点在目标下一次系统调用入口或信号投递返回点生效，
`wait4` 以 `(stop_sig<<8)|0x7f` 上报停点；**不做跨空间读写、寄存器读写、单步**（无跨空间访存原语、无 port 帧布局访问、无硬件单步），一律如实 `-EOPNOTSUPP` 并写进边界。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（x86_64 内核 6.18.58.1-microsoft-standard-WSL2，用户 `xw`；`t77_probe.c`/`t77_probe2.c`，`errno` 数值如实记录）：

| 用例 | WSL 6.18 实测 | 本层现状（T76） | 本批判定 |
|------|---------------|------------------|---------|
| 未跟踪/不存在目标 | 未被跟踪时 `PEEKTEXT`/`GETREGS`/`SETOPTIONS` 对 self → `-1` errno=3(`ESRCH`)；`ATTACH 999999` → errno=3；`bad request 0x9999`（未跟踪目标）→ errno=3（**attach/跟踪关系检查先于请求号解码**） | `{117u,-LX_ENOSYS}` | **同：请求号检查在内层，先判 `tid`/进程存在与跟踪关系（`-ESRCH`），再判请求号与参数** |
| TRACEME + 停点 | 子进程 `TRACEME` + `raise(SIGSTOP)`：父 `waitpid` 得 `WIFSTOPPED=1`、`WSTOPSIG=19(SIGSTOP)`；`PTRACE_SYSCALL sig 0` 后停点 `WSTOPSIG=133(0x85=SIGTRAP|0x80)`（`TRACESYSGOOD`），event=0 | 无 | **同：TRACEME 已跟踪 `-EPERM`、无父进程 `-EPERM`；停点信号：信号停点为该信号，SYSCALL 在 `opts&TRACESYSGOOD(1)` 时 `0x85` 否则 `5`；`wait4` 状态 `(sig<<8)|0x7f`；停点不是由 `raise` 触发，而是目标在下一次 syscall 入口（或返回点）停住（异步抢占做不到，见边界 2）** |
| `SETOPTIONS` 掩码 | `0x4`(TRACEVFORK)/`1`(TRACESYSGOOD)/`0x100000`(EXITKILL)/`0` → 0；`0x200000`(SUSPEND_SECCOMP) → `-1` errno=1(`EPERM`)；`0x2000000`(未知位) → errno=22(`EINVAL`) | 无 | **同：已知选项掩码 `0x3000FF`（`0xFF`｜`0x100000`｜`0x200000`），掩码外未知位 → `-EINVAL`；已知但本层未支持位（除 `TRACESYSGOOD(1)` 外）→ `-EOPNOTSUPP`（如实，不冒充；`SUSPEND_SECCOMP` 与 WSL 的 `-EPERM` 差异记录在 §1.2）；支持 `TRACESYSGOOD(1)` 与保留设置其余已知位，成功写 `opts` 返回 0** |
| 非法信号 | `PTRACE_SYSCALL`/`CONT`/`DETACH` 传 sig=99 → `-1` errno=5(`EIO`) | 无 | **同：`data < 0 || data >= LX_NSIG(32)` → `-EIO`（Linux `ptrace_resume` 口径）** |
| 已停点上的参数校验 | 已停下目标上 `GETREGS NULL` → errno=14(`EFAULT`)；`GETEVENTMSG NULL` → 14；`PEEKDATA addr=0` → errno=5(`EIO`)；`SETSIGINFO NULL`/`GETSIGINFO NULL` → 14；`LISTEN addr!=0` → 5；`SEIZE 999999` → 3；`bad request 0x9999` → 5(`EIO`) | 无 | **请求号未知（对已跟踪目标）→ `-EIO`；本层不做的请求（PEEK*/POKE*/GET|SETREGS/FPREGS/FPXREGS/GETEVENTMSG/GET|SETSIGINFO/GET|SETREGSET/LISTEN/PEEKSIGINFO/SIGMASK/SECCOMP_*/SINGLESTEP）→ 恒 `-EOPNOTSUPP`（不冒充成功、不回 0；与 WSL 的 EIO/EFAULT 差异记录在 §1.2）** |
| 控制面正向 | `SETOPTIONS` 已停目标 → 0；`DETACH` → 0 且子进程正常退出（`WIFEXITED=1 status=0`）；`DETACH 0` → 0；`SEIZE 999999` → 3 | 无 | **同：`CONT`/`SYSCALL`/`DETACH`/`KILL` 要求 `used && tracer==me && stopped` 否则 `-ESRCH`；`SETOPTIONS` 要求 `used && tracer==me`（不要求已停）；`ATTACH`/`SEIZE` 目标存在且非自身且未被跟踪，否则 `-ESRCH`/`-EPERM`** |
| 槽位与档位 | — | 表态表 117 行 | **`lx_ptrace_t s_pt[ARKRTOS_TASK_MAX_NUM]`（每任务一项，含 `used/tracer/opts/stopped/reported/resume/...`）；仅 `ARKRTOS_USE_LINUX_FORK==1` 档编入（`#if` 守卫），其余七档保留 `s_lx_unsup[]` 的 117 行 → `-ENOSYS`；`LX_SIGTRAP(5)`/`LX_SIGCONT(18)` 新定义；FORK 宿主档以 `-DARKRTOS_HOST_NO_PORT_RESTART=1` + 用例槽 `arkrtos_port_svc_restart` 桩可测停点/重放；`wait4` options 放宽到 `WNOHANG|WUNTRACED(2)|__WALL(0x40000000)|__WCLONE(0x80000000)`（`WCONTINUED(8)` 仍 `-EINVAL`）；0 告警** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只做 `ptrace(117)` 控制面受限真实现，**只在 `ARKRTOS_USE_LINUX_FORK == 1` 档编入**（其余七档保留表态表 `-ENOSYS`，不声称支持）；状态表 `s_pt[ARKRTOS_TASK_MAX_NUM]` 全局单份，每任务一项，登记时记任务代次 `gen`，代次不匹配视为未跟踪。
2. **没有异步抢占**：`ATTACH`/`SEIZE`/`INTERRUPT`/`TRACEME` 的初始停点不能在目标任意用户 PC 处打断，只能在目标**下一次 Linux ABI 系统调用入口或信号投递返回点**生效（`INTERRUPT` 以 `SIGTRAP` 停、`ATTACH` 以 `SIGSTOP` 停、`TRACEME` 无初始停点）。
3. **没有跨空间访存原语、没有 port 帧布局访问、没有硬件单步**：`PEEKTEXT`/`PEEKDATA`/`PEEKUSER`/`POKETEXT`/`POKEDATA`/`POKEUSER`/`GETREGS`/`SETREGS`/`GETFPREGS`/`SETFPREGS`/`GETFPXREGS`/`SETFPXREGS`/`SINGLESTEP`/`GETEVENTMSG`/`GETSIGINFO`/`SETSIGINFO`/`GETREGSET`/`SETREGSET`/`LISTEN`/`PEEKSIGINFO`/`GETSIGMASK`/`SETSIGMASK`/`SECCOMP_GET_FILTER`/`SECCOMP_GET_METADATA` 一律如实 `-EOPNOTSUPP`（不返回 0 冒充成功；WSL 对其中部分回 `-EIO`/`-EFAULT`/成功，差异如实记录）。
4. `PTRACE_SYSCALL` 只在**入口**停（没有出口停），且只停一次（置 `syscall_step=1`，下一次入口停住后清除，除非 tracer 再次 `PTRACE_SYSCALL`）。
5. 没有 `execve` 停（`PTRACE_O_TRACEEXEC` 不接受，见边界 8）、没有 fork/vfork/clone 事件停；`PTRACE_O_TRACEFORK/TRACEVFORK/TRACECLONE/TRACEEXEC/TRACEVFORKDONE/TRACEEXIT/TRACESECCOMP/EXITKILL/SUSPEND_SECCOMP` 位**可写入保存**（`SETOPTIONS` 不报错），但**不产生对应事件效果**——如实声明只实现 `TRACESYSGOOD`（`opts & 1`）；`EXITKILL` 不在 tracer 退出时杀 tracee（tracer 退出只清跟踪关系，边界 11）。
6. 没有 seccomp TRAP 路径停点（T24 的 `seccomp` TRAP 仍投 `SIGSYS` 并回 `-ENOSYS`，不进入 ptrace 停点）。
7. `wait4` 停点上报只覆盖**已退出/存活子进程扫描循环中的自己儿子**：`s_child[i]` 中 `parent==me`、代次匹配且 `s_pt[pid-1].used && tracer==me && stopped && !reported` 时，写 `status=(stop_sig<<8)|0x7f` 并返回 `pid`（不受 `WNOHANG`/`WUNTRACED` 限制，等价 Linux 有被跟踪子进程时的停点报告）；`waitid` 不报停点（不改 `lx_waitid`）；`__WALL(0x40000000)`/`__WCLONE(0x80000000)` 接受但等同普通等待（无 clone 区分）。
8. `SETOPTIONS` 只认已知掩码 `0x3000FF`，掩码外未知位 → `-EINVAL`；已知但本层未实现选项位（除 `TRACESYSGOOD(1)` 外）→ `-EOPNOTSUPP`（WSL 对 `SUSPEND_SECCOMP(0x200000)` 回 `-EPERM`，差异记录）；`opts` 成功写入后返回 0。
9. 未知请求号（对已跟踪目标）→ `-EIO`；对未跟踪/不存在目标先判 → `-ESRCH`（与 WSL 实测顺序一致，边界 3 的请求在目标校验通过后仍回 `-EOPNOTSUPP`）；非法信号（`<0 || >=LX_NSIG(32)`）→ `-EIO`；`SEIZE`/`INTERRUPT` 的 `addr!=0` → `-EINVAL`。
10. 停点/重放依赖 `arkrtos_port_svc_restart` 与 `arkrtos_task_block_in_critical(LX_WAIT_SLICE_MS)`：宿主 FORK 档编译加 `-DARKRTOS_HOST_NO_PORT_RESTART=1` 并由用例槽提供桩返回 `g_restart_rc`（默认 -1，需在用例里置 0 才可停）；`restart` 不可用（返回非 0）时如实回 `-ENOSYS`（入口停点回滚不留悬挂状态；返回点停点恢复到正常信号投递），**不假装停过**。
11. 生命周期：`arkrtos_linux_abi_on_task_exit`（FORK 版）在越界检查后清 `s_pt[task-1]`（清前若 `used && tracer 活 && s_lx_wait[tracer-1]` 唤醒 tracer），并把 `tracer==task_id` 的其余 tracee 项清掉（`used=0`）并唤醒其目标，避免永久 stopped；tracer 退出后跟踪关系解除（无 `EXITKILL` 杀 tracee）；`arkrtos_linux_abi_reset` 清零整个 `s_pt[]`。
12. `LX_RET_RETRY`/`LX_RET_PTR_DONE`/`LX_RET_EXEC_DONE` 提前返回路径不做返回点停；返回点停点只在 `lx_finish` 的 `lx_ret` 之后触发：有未阻塞挂起信号时取最低编号信号，清其 pending 位，置停点 `at_return=1, stop_sig=sig, resume=1, resume_rc=rc`，唤醒 tracer，`restart` 成功时阻塞并跳过本次 `lx_signal_deliver`（下次重放时置 `replay=1` 再投递该信号）；`restart` 失败回滚 pending 位并走正常投递。
13. 入口停点钩子在 `arkrtos_linux_abi_try` 的 `lx_nr_norm` 成功之后、`lx_sec_guard` 之前调用；返回 1 时 `try` 直接返回（当前调用不分发、不计数）；`replay` 重放时直接 `lx_ret(resume_rc)` + `lx_signal_deliver` 并返回 1。
14. 宿主用例覆盖上述全部正向与反假绿判据；T30 旧断言 `ptrace(117) == -ENOSYS` 按档订正（非 FORK 档 `-ENOSYS`，FORK 档走真实现）；其他 T 批行为不变。
15. 本批按用户指示**全部功能做完后统一测试**（实现 + 宿主用例 + 覆盖率补测 + 八档构建 + 三门禁 + 全量 `ci_gate.py --jobs 8`，门禁串行），一次性回填文档并逐文件 `git add` 提交推送；覆盖率基线 97.60 只升不降、不改阈值、禁 `--update`；不碰 17 个用户 WIP 文件，不 add `docs/api/Ark RTOS_API参考.md`；`kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、路线图、本判据文档保持纯 CRLF，`docs/README.md`/`docs/README.en.md`/`docs/已知限制.md`/`tools/coverage_gate.py` 保持纯 LF。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t77` 经 `call(c, T_NR_PTRACE, req, pid, addr, data)` 与 `t13_tcb_set`/`t13_bind`/`g_restart_rc`/`g_block_calls` 等假入口断言）：
1. 档位判序：非 FORK 档 `ptrace(任意)` 恒 `-ENOSYS`（T30 旧断言按档订正）；FORK 档首次调用进入真实现（`s_lx_unsup` 的 117 行在 FORK 档被 `#if` 排除，`lx_dispatch` 有 `case LX_SYS_PTRACE`）。
2. TRACEME：对未跟踪的当前任务，无父进程（`s_child[]` 找 `pid==me` 且代次匹配）→ `-EPERM`；有父进程 → 0 且登记 `used=1, tracer=parent, gen=task_table[me-1].generation`；已跟踪（`used`）→ `-EPERM`。
3. 目标校验顺序：对未跟踪目标发任意请求（含未知请求号 `0x9999`、`GETREGS`、`PEEKTEXT`）→ `-ESRCH`（不是 `-EOPNOTSUPP`/`-EIO`/`-EINVAL`）；`ATTACH`/`SEIZE` 不存在的 pid 或已退出任务 → `-ESRCH`；目标是自己或已被跟踪 → `-EPERM`。
4. ATTACH/SEIZE 正向：ATTACH 成功返回 0，登记 `used=1, tracer=me, attach_pending=1, stop_sig=SIGSTOP(19)`，目标在 `s_lx_wait` 时被唤醒；SEIZE 成功返回 0 且 `attach_pending=0`；`SEIZE addr!=0` → `-EINVAL`；`SEIZE data` 按 SETOPTIONS 规则（未知位 `-EINVAL`、未实现位 `-EOPNOTSUPP`）。
5. INTERRUPT：未跟踪或 tracer!=me → `-ESRCH`；`addr!=0` → `-EINVAL`；未停目标 → 置 `attach_pending=1, stop_sig=SIGTRAP(5)` 并唤醒；已停 → 返回 0。
6. CONT/SYSCALL/DETACH/KILL 前提：要求 `used && tracer==me && stopped`，否则 `-ESRCH`；`data>=LX_NSIG(32)` 或 `<0` → `-EIO`（CONT/SYSCALL/DETACH）；`data!=0` 时向目标注入该信号（`LX_SI_USER`）；SYSCALL 置 `syscall_step=1`、CONT 清 0；DETACH 清整项 `used=0` 并唤醒目标，之后目标恢复正常执行（不再停）；`DETACH 0` 返回 0；KILL 向目标发 `LX_SIGKILL`。
7. SETOPTIONS：未跟踪/非 tracer → `-ESRCH`；`data & ~0x3000FF`（如 `0x2000000`）→ `-EINVAL`；`data & ~1` 且落在已知掩码内（如 `0x4`、`0x100000`、`0x200000`）→ `-EOPNOTSUPP`；`0`/`1` 成功返回 0 且写入 `opts`；不要求已停（目标运行中也可设）。
8. 不支持请求：`PEEKTEXT(1)`/`PEEKDATA(2)`/`PEEKUSER(3)`/`POKETEXT(4)`/`POKEDATA(5)`/`POKEUSER(6)`/`SINGLESTEP(9)`/`GETREGS(12)`/`SETREGS(13)`/`GETFPREGS(14)`/`SETFPREGS(15)`/`GETFPXREGS(18)`/`SETFPXREGS(19)`/`GETEVENTMSG(0x4201)`/`GETSIGINFO(0x4202)`/`SETSIGINFO(0x4203)`/`GETREGSET(0x4204)`/`SETREGSET(0x4205)`/`LISTEN(0x4208)`/`PEEKSIGINFO(0x4209)`/`GETSIGMASK(0x420a)`/`SETSIGMASK(0x420b)`/`SECCOMP_GET_FILTER(0x420c)`/`SECCOMP_GET_METADATA(0x420d)`，对已跟踪目标恒 `-EOPNOTSUPP`（不得返回 0 不得返回 `-EIO` 冒充）；未知请求号（如 `0x9999`）对已跟踪目标 → `-EIO`。
9. 入口停点：`PROCESS_ON_TRACEE` 任务在下一次 Linux ABI 入口（`arkrtos_linux_abi_try`）时，若有 `attach_pending` 置停点并以对应 `stop_sig` 停（`stopped=1, reported=0, entry_stop=1, at_return=0`）；若 `syscall_step` 置停点且 `stop_sig = (opts&1) ? (0x80|SIGTRAP) : SIGTRAP`（`0x85`/`5`）；唤醒 tracer 若在 `s_lx_wait`；`restart` 成功时调用 `block_in_critical(LX_WAIT_SLICE_MS)` 并让 `try` 直接返回（不分发该次调用）；重放时清 `resume`、`lx_ret(resume_rc)`、`lx_signal_deliver` 并返回 1。
10. wait4 停点上报：`wait4` 允许 options `WNOHANG|WUNTRACED(2)|__WALL(0x40000000)|__WCLONE(0x80000000)`，`WCONTINUED(8)` 仍 `-EINVAL`；扫描子进程时对被跟踪已停未报子进程写 `status=(stop_sig<<8)|0x7f`（`WIFSTOPPED=1`、`WSTOPSIG=stop_sig`），置 `reported=1`，返回 pid（`WNOHANG` 也上报）；NULL status 忽略写；已报过的停点不再重复上报；不因 `WUNTRACED` 未置而漏报。
11. 返回点停点与重放：目标系统调用返回后若存在未阻塞挂起信号，`lx_ptrace_return_hook` 取最低编号信号、清 pending 位、置 `stopped=1, reported=0, at_return=1, stop_sig=sig, resume=1, resume_rc=rc`、唤醒 tracer，`restart` 成功时阻塞并返回 1 跳过 `lx_signal_deliver`；下次入口钩子 `replay=1` 重放 `lx_ret(resume_rc)` 并投递该信号；`restart` 失败时回滚 pending 位、清停点状态并正常投递。
12. `restart` 不可用降级：入口停点 `arkrtos_port_svc_restart` 返回非 0 时回滚停点状态（`stopped=0` 等）并如实返回 `-ENOSYS`；返回点停点 `restart` 失败时回滚 pending 位与停点状态，正常走 `lx_signal_deliver`（不得假停）；`block_in_critical` 被真实调用（`g_block_calls` 递增、`g_block_ms==LX_WAIT_SLICE_MS`）。
13. 生命周期：`on_task_exit` 清 `s_pt[task-1]` 并在 tracer 阻塞于 `s_lx_wait` 时唤醒；tracer 自己退出时清理所有 `tracer==task_id` 的 tracee 项并唤醒其目标（不留永久 stopped）；代次不匹配（`gen` 变了）的 `s_pt` 项视为未跟踪；`arkrtos_linux_abi_reset` 清空 `s_pt[]`。
14. 反假绿——不得假成功：不支持请求必须 `-EOPNOTSUPP`（不得 0）；对未跟踪目标的未知请求必须 `-ESRCH`（不得 `-EIO`）；`SEIZE addr!=0` 必须 `-EINVAL`；非法信号必须 `-EIO`；停点未上报前 `wait4` 必须上报停点而非当活进程返回 0；DETACH 后目标必须再走正常路径（不得继续停）；`restart` 失败必须 `-ENOSYS`/正常投递而非假停；`SETOPTIONS` 未知位必须 `-EINVAL`。
15. 反假绿——覆盖率与范围：八档 0 failed 且 0 告警（FORK 档 `-DARKRTOS_HOST_NO_PORT_RESTART=1`、其余档不变）；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 全量零告警；`icount_stack_gate` 10 passed / 0 failed；覆盖率并集 ≥97.60（禁 `--update`、不改阈值）；全量 `ci_gate.py --jobs 8 --timeout 2400` 中 `doc-index` 通过（`api-doc` 因 17 WIP 注释预期 stale 失败如实说明，`imx6ul-linux` 如再现既有 WIP 串口撕裂如实记录）；不改系统调用号表语义（117 从非 FORK 表态表移入 FORK 真实现分派）、不碰 17 个用户 WIP 文件；换行约束同 §1.2 边界 15。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_SIGTRAP(5)`/`LX_SIGCONT(18)`、`LX_PTRACE_*` 请求号与选项掩码常量、`LX_WUNTRACED`/`LX___WALL`/`LX___WCLONE`；`lx_ptrace_t`/`s_pt[ARKRTOS_TASK_MAX_NUM]`（FORK 档守卫）；`lx_ptrace()` 请求矩阵；`lx_ptrace_entry()`（`arkrtos_linux_abi_try` 中 `lx_nr_norm` 之后 `lx_sec_guard` 之前调用）；`lx_ptrace_return_hook()`（`lx_finish` 的 `lx_ret` 之后调用）；`lx_wait4` options 扩展与停点上报；`arkrtos_linux_abi_reset` 清表；`on_task_exit`（FORK 版）清理与唤醒；`s_lx_unsup` 117 行加 `#if (ARKRTOS_USE_LINUX_FORK != 1)` 守卫；`lx_dispatch` 加 `case LX_SYS_PTRACE`。
- `kernelsrc/tests/test_linux_abi_host.c`：FORK 桩块新增 `arkrtos_port_svc_restart` 桩；`t_t77`（含覆盖率补测 `t_t77cov`）与 main 接线；T30 旧 `ptrace == -ENOSYS` 断言按档订正。
- `tools/coverage_gate.py`：`linuxabifork` 档 defs 加 `-DARKRTOS_HOST_NO_PORT_RESTART=1`。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。

## 4. 实现附记（读数后事实订正，不改 §2 判据数值）

- 构建宏订正：§1.2 边界 10 / §2 判据 15 / §3 写的 FORK 档「`-DARKRTOS_HOST_NO_PORT_RESTART=1` + 用例槽提供 `arkrtos_port_svc_restart` 桩」在实现时改为 `-DARKRTOS_HOST_PORT_RESTART_VAR=1`：`kernelsrc/src/arkrtos_linux_abi.c` 的 `arkrtos_port_svc_restart` fallback 增加该分支直接返回 `g_restart_rc`（默认 -1，用例需要停点/重放时置 0、结束时恢复 -1），`kernelsrc/tests/test_linux_abi_host.c` 的 `ck_pending` 守卫加 `|| defined(ARKRTOS_HOST_PORT_RESTART_VAR)`，FORK 桩块**未**新增 restart 桩，`tools/coverage_gate.py` 的 `linuxabifork` 档 defs 改用该宏。原因：`-DARKRTOS_HOST_NO_PORT_RESTART=1` 会翻转测试文件中大量 `#if defined(ARKRTOS_HOST_NO_PORT_RESTART)` / `#if !defined(...)` 分支，使 T10/T33/T70C3/T73/T74 等既有通用阻塞用例在 FORK 档逐任务进程槽隔离下 71 条假红（返回 -9）；新宏只影响 `arkrtos_linux_abi.c` fallback 与 `ck_pending` 守卫，对其它档位与既有分支零影响。
- 覆盖率补测：未新增 `t_t77cov`——判据 15 只要求并集 ≥97.60 且禁 `--update`，本轮并集 97.68%（较 T76 97.63% 上升），补测不需要。
- 读数：八档 default 12149 / socket 18260 / 64 17700 / fork 12936（T77 用例仅在 FORK 档）/ combo 18426 / sigio 12149 / sigio_socket 18441 / sigio_64 17881 checks、0 failed，八档构建 0 告警；覆盖率并集 97.68%；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 322 TU 零告警；`icount_stack_gate` 10 passed / 0 failed；全量 `ci_gate.py --jobs 8 --timeout 2400` 141 passed / 2 failed / 0 skipped（`api-doc` 17 个用户 WIP 致 stale 预期失败；`imx6ul-linux` 既有 WIP 串口撕裂，非本批回归）。
