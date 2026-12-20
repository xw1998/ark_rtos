# T90：目录游标 64 位 / socket 凭证 / SA_RESTART / ptrace 子集 / 作业控制（选型与判据，起批前冻结）

日期：2026-12-20　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「做完了吗？没有能做的了？」与「继续把剩下的语义欠账全部做完，别一批批停，做完统一跑门禁再汇报」：把 §3.2 中仍可兑现且未收口的语义差异一次做完——目录游标 64 位（`lseek`/`lseek64` 与 `getdents64` 不再截断 32 位）、`SO_PASSPIDFD`/`SO_PEERPIDFD`/`SO_PEERSEC`/`SO_PEERGROUPS` 套接字凭证选项、`SA_RESTART` 被信号打断后的 syscall 重启判定、ptrace 可做子集（`GETSIGMASK`/`SETSIGMASK`/`GETSIGINFO`/`SETSIGINFO`/`GETEVENTMSG`/`SECCOMP_GET_FILTER`/`SECCOMP_GET_METADATA`）、以及真实作业控制（`SIGSTOP` 停住/`SIGCONT` 继续 → `WUNTRACED`/`WCONTINUED`/`CLD_STOPPED`/`CLD_CONTINUED` 上报）；结构性不可兑现项维持诚实边界并给证据，不造假。

## 1. 选型

### 1.1 逐条选型依据

- **以 WSL2 6.18 实测为最高口径**：本轮各条先由 WSL2 6.18 探针（`t90_probe1..8.c`）确认 Linux 返回码/判序/结构布局（含 `lseek` 目录游标上限、`SO_PEERPIDFD` 长度语义、`SO_PEERGROUPS` `-ERANGE` 判序、`SA_RESTART` 对睡眠类 syscall 不重启、`GETSIGMASK` 长度 `-EINVAL`、`SETSIGMASK` 对 `SIGKILL`/`SIGSTOP` 位静默清除、`GETEVENTMSG` 写 0 且 `SECCOMP_*GET` 返回 `-EACCES`、`WCONTINUED` 停信号与继续信号的状态字），再改 `kernelsrc/src/arkrtos_linux_abi.c` 对齐；测试断言以实测为准。
- **目录游标 64 位（全档）**：
  - `lx_ofd_t` 增独立字段 `unsigned long long dir_off;`（不再复用 `off` 的 32 位空间）；`lx_ofd_alloc`、`lx_ofd_unref_by_idx`、`reset` 的 `s_ofd` 清理循环、`s_ofd_dummy` 一并清 0。
  - `lx_seek_core` DIR 分支：`SEEK_SET`/`SEEK_CUR` 以 `dir_off` 计算，`base<0` → `-EINVAL`（去掉 0xFFFFFFFF 上限与 `-EOVERFLOW`）；`SEEK_END` 以 `LLONG_MAX` 为目录尾（`base = LLONG_MAX + off`），`off>0` 溢出或 `base<0` → `-EINVAL`，不再要求 `off==0`；写回 `dir_off=(unsigned long long)base`、`*p_out=base`。
  - `lx_getdents64`：`skip` 改 `unsigned long long`，边界读 `dir_off`；`readdir` 失败置 `dir_off=skip` 回 0；`d_off = dir_off + 1u`；末尾 `dir_off++`；不触碰普通文件/管道的 `off`。
- **socket 凭证选项（SOCKET 档）**：
  - 常量两处（主定义块与 `#ifndef LX_SO_TYPE` 兜底块）增 `LX_SO_PEERSEC (31)`、`LX_SO_PEERGROUPS (59)`、`LX_SO_PASSPIDFD (76)`、`LX_SO_PEERPIDFD (77)`。
  - `lx_sp_t` 增 `uint8 passpidfd;`（bit0 A/bit1 B，用 `lx_sp_epbit(ep)`），sp 初始化清 0。
  - `lx_sp_op_local` setsockopt：`PASSPIDFD` 与 `PASSCRED` 同判序（`optlen<4ul` `-EINVAL`、NULL/拷贝失败 `-EFAULT`、非零置位/零清位）；其余非 `PASSCRED` 仍 `-ENOPROTOOPT`。
  - `lx_sp_op_local` getsockopt：`PASSPIDFD` 并入 `PASSCRED`/`PEERCRED` 的通用截断拷贝路径（obj[0]=bit?1:0，osz=4）；`PEERSEC` 在 level 判后直接 `-LX_ENOPROTOOPT`（无 LSM）；`PEERGROUPS`：`lenp==0` `-EFAULT`、读 len 失败 `-EFAULT`、`len<0` `-EINVAL`、`len<4` 写回 len=0 回 `-LX_ERANGE`、`len>=4 && val==0` `-EFAULT`、成功写回 len=0 回 0（无附加组不写 val）；`PEERPIDFD`：`lenp==0` `-EFAULT`、读 len 失败 `-EFAULT`、`len<0` `-EINVAL`、`n=min(len,4)`、`n==0` 写回 len=0 回 0 且不分配 fd、`n>0 && val==0` `-EFAULT`、成功则经新增 `lx_pidfd_new_for(pid)` 分配 pidfd（复用 `lx_pidfd_open` 的建槽逻辑，找空槽满 `-ENFILE`、`used=1,refs=1,pid,mreleased=0`、FORK 下有效目标任务取 generation、`lx_fd_install(LX_FD_PIDFD, oi, 0u)` 失败回滚）、小端写入 `n` 字节到 val（拷贝失败回滚 fd：`lx_fd_find` + `lx_fd_release(lx_proc_cur(), idx)` 回 `-LX_EFAULT`）、写回 len=n 回 0。
  - `lx_pidfd_new_for` 定义在 `lx_sp_op_local` 之前；取 pid 用对端 `peer_pid`（未连接/无对端 pid 时按自身 pid）。
- **`SA_RESTART`（全档）**：
  - 常量 `#define LX_SA_RESTART (0x10000000UL)`。
  - 新增 `lx_sig_restart_want()`：取 `s_sig_pending & ~s_sig_blocked` 最低位信号，与 `lx_sig_pick` 同判据——`SIG_IGN`/`SIG_DFL` → 0，用户 handler 且 `flags & LX_SA_RESTART` → 1，否则 0。
  - 新增 `lx_restart_blocked(uint32 num)` 黑名单（Linux 语义下即使 `SA_RESTART` 也**不**重启的睡眠/等待类）：`PSELECT6`/`PSELECT6_TIME64`/`PPOLL`/`PPOLL64`/`EPOLL_PWAIT`/`EPOLL_PWAIT2`/`NANOSLEEP`/`CLOCK_NANOSLEEP`/`CLOCK_NANOSLEEP64`/`ARM_NANOSLEEP32`/`ARM_CLOCK_NANOSLEEP32`/`ARM_CLOCK_NANOSLEEP64`/`FUTEX`/`FUTEX64`/`FUTEX_WAITV`/`MSGSND`/`MSGRCV`/`SEMOP`/`SEMTIMEDOP`/`SEMTIMEDOP_TIME64`/`RT_SIGSUSPEND`/`RT_SIGTIMEDWAIT`/`RT_SIGTIMEDWAIT64`/`IO_GETEVENTS`/`IO_PGETEVENTS`/`IO_PGETEVENTS_TIME64`/`IO_URING_ENTER`。
  - `lx_finish` 在 `lx_ret(p_svc_ctx, rc)` 之前插入：`rc == -LX_EINTR` 且非黑名单且 `lx_sig_restart_want()!=0` 且非 ptrace 停点（FORK 下 `lx_pt_slot((int32)arkrtos_current_task_id)==0`），调用 `arkrtos_port_svc_restart(p_svc_ctx)` 成功则不写 ret、直接 `lx_signal_deliver(p_svc_ctx, rc)` 并 return（重放时重新进入分发；端口不支持 restart 时保持 `-EINTR` 不吞错）。
- **ptrace 可做子集（FORK 档）**：
  - `lx_ptrace_t` 增 `uint8 sinfo[LX_SIGINFO_BYTES]; uint8 sinfo_set;`，`lx_pt_clear` 清 `sinfo_set=0`。
  - `lx_ptrace` 从 unsup 24 项中移出 7 项单独实现（每项先 `(p==0)||(p->tracer!=me)` → `-LX_ESRCH`）：`GETSIGMASK`（`addr!=8ul` `-EINVAL`、`data==0` `-EFAULT`、写 8 字节低 4=`sig_blocked`、高 4 零）；`SETSIGMASK`（同校验，读 8 字节取低 32 位，清 `SIGKILL`/`SIGSTOP` 位后写回 `sig_blocked`）；`GETSIGINFO`（`data==0` `-EFAULT`；`sinfo_set` 用存下的 128B，否则清零后按停点 `stop_sig` 与 `s_proc[slot].si[stop_sig]` 回填 signo/errno/code/pid/uid，按 `LX_ABI_ILP32` 配对 `lx_sig_wr32`/`lx_sig_wr64`；128B 拷贝失败 `-EFAULT`）；`SETSIGINFO`（`data==0` `-EFAULT`；拷入 128B 置 `sinfo_set=1`）；`GETEVENTMSG`（`data==0` `-EFAULT`；写 4/8 字节 0）；`SECCOMP_GET_FILTER`/`SECCOMP_GET_METADATA` 直接 `-LX_EACCES`。其余 17 项仍 `-LX_EOPNOTSUPP`，未知 `-LX_EIO`。
- **真实作业控制（FORK 档）**：
  - 新增 `lx_job_t`（`stopped`/`reported`/`cont_pending`/`entry_resume`、`stop_sig`、`resume_rc`）与 `s_job[ARKRTOS_TASK_MAX_NUM]`，随 `s_lx_wait` 定义。
  - `lx_job_stop(p_ctx, sig, rc)`：临界区置 `stopped=1, stop_sig, reported=0, cont_pending=0, entry_resume=1, resume_rc=rc`，`arkrtos_port_svc_restart` 成功则 `block_in_critical(LX_WAIT_SLICE_MS)` 返回 1（停住当前 syscall 不写 ret），失败回滚清 `stopped`/`entry_resume` 返回 0。
  - `lx_sig_pick(p_sa, p_ctx, rc)` 签名扩展；`SIG_DFL` 且 `sig==LX_SIGSTOP` 时 FORK 下调 `lx_job_stop(...)`，成功返回 0（投递为空、停住），失败/非 FORK 仍 `s_sig_stop_ignored++` 返回 0；`sig==LX_SIGKILL` 维持原退出路径。`lx_signal_deliver(p_ctx, rc)` 签名扩展并同步 3 处既有调用点（ptrace replay 传 `rrc`、seccomp RET_TRAP 传 `-LX_ENOSYS`、`lx_finish` 传 `rc`）。
  - `lx_job_entry(p_svc_ctx)`：在 `arkrtos_linux_abi_try` 中 `lx_ptrace_entry` 之后、`lx_sec_guard` 之前调用——`stopped` 时 `restart` 成功后重新阻塞（或失败清 stopped 写 `-LX_ENOSYS` 返回 1）；`entry_resume` 时取 `resume_rc`、写回 ret 并投递信号后返回 1（重放停在 syscall 入口、不重入分发）。
  - `lx_sig_send` 跨任务路径临界区内（FORK）：目标 `stopped` 时 `SIGCONT(18)` → 清 `stopped`/`reported` 置 `cont_pending=1` 并唤醒；`SIGKILL(9)` → 清 `stopped`/`cont_pending` 并唤醒；其它仍按 `s_lx_wait` 唤醒。
  - `lx_wait4` 子循环在 ptrace 停点块之后、活子跳过之前：`stopped && !reported && (options & WUNTRACED)` → 状态 `(stop_sig<<8)|0x7F`，`copy_to_user` 成功后才置 `reported=1` 并返回子 pid；`cont_pending && (options & WCONTINUED)` → 状态 `0xFFFFu`，清 `cont_pending` 返回子 pid。
  - `lx_waitid` 子循环活子块内（ptrace WSTOPPED 块之后）加作业块：`(options & LX_WSTOPPED) && stopped && !reported` → `found_code=LX_CLD_STOPPED(5)`、`found_status=stop_sig`、`found_job_kind=1`；`(options & LX_WCONTINUED) && cont_pending` → `found_code=LX_CLD_CONTINUED(6)`、`found_status=LX_SIGCONT(18)`、`found_job_kind=2`；消费逻辑（非 `WNOWAIT`）按 `found_job_kind` 置 `reported=1` 或清 `cont_pending`。
  - 退出/复位清理：`arkrtos_linux_abi_on_task_exit` 在 `lx_pt_on_exit` 之后清 `s_job[task_id-1]`；`arkrtos_linux_abi_reset` 的 FORK 循环逐字节清 `s_job[i]`。
- **文档**：新建本判据文档，回填 `docs/README.md`/`docs/README.en.md`、`docs/已知限制.md`/`docs/已知限制.en.md`、`docs/Linux二进制100%兼容-口径与路线图.md`（§3 读数行、§3.2 对应行、§4 T90 批行、§7 读数串）、`docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md` 对应口径。

### 1.2 诚实边界

1. **ptrace 仍有 17 项 `-EOPNOTSUPP`**：`PEEKTEXT`/`POKETEXT`/`PEEKDATA`/`POKEDATA`/`PEEKUSER`/`POKEUSER`/`GETREGSET`/`SETREGSET`/`PEEKSIGINFO`/`GETSIGINFO` 之外尚有 `SETREGS` 族、`LISTEN`、`SECCOMP_GET_FILTER` 之外的注入类等本层不做；`GETEVENTMSG` 只回 0（无 fork 事件队列）；`SECCOMP_GET_*` 如实 `-EACCES`（无子进程 seccomp 元数据可读）；`GETSIGINFO` 无 `SETSIGINFO` 时按停点信号回填，不模拟内核 `si_addr` 等复杂字段。
2. **`SO_PEERSEC` 恒 `-ENOPROTOOPT`**（本层无 LSM/安全标签）；**`SO_PEERGROUPS` 成功返回长度 0**（本层无附加组模型）；`SO_PASSPIDFD`/`SO_PEERPIDFD` 只维护「是否开启 + 对端 pid」，不投递 SCM_PIDFD 辅助消息；pidfd 受 `LX_PIDFD_MAX=2` 槽上限约束（满 `-ENFILE`）。
3. **`SA_RESTART` 只在端口支持 restart 时生效**：`NO_PORT_RESTART` 档与 `g_restart_rc=-1` 保持 `-EINTR` 不吞错；被 ptrace 跟踪（停点）时不自动重启；黑名单 27 个睡眠/等待类 syscall 即使带 `SA_RESTART` 也按 Linux 语义不重启；重启的「信号处理帧」由用户侧 restorer 返回后重放 syscall，内核不保存用户寄存器参数（沿用 `arkrtos_port_svc_restart` 既有机制）。
4. **作业控制简化**：只有 `SIGSTOP`（`SIG_DFL`）停住、`SIGCONT` 继续、`SIGKILL` 杀停住进程三条路径；无 `SIGTSTP`/`SIGTTIN`/`SIGTTOU` 终端停止语义、无 `PTRACE_SEIZE` 事件、无 ptrace 停点与作业停点并存时的内核式优先级；停住状态下非 `SIGCONT`/`SIGKILL` 信号只置 pending 不唤醒（重放时再投递）；`exit/reset` 清 `s_job`。
5. **目录游标**：`dir_off` 是每 ofd 的 64 位记录号，`SEEK_END` 固定以 `LLONG_MAX` 为目录尾（目录无真实字节长度）；`d_off` 随游标 +1；不改变普通文件/管道 `off` 语义。
6. **结构性不可兑现（不在本轮范围，继续如实列）**：`fanotify` 挂载载荷、`memfd_secret` 硬件级保密、`shmat SHM_RDONLY`/跨任务 `SHM_REMAP`、`userfaultfd` 缺页事件源、21 行 `s_lx_unsup[]`、`seccomp` 对本内核自有 SVC 入口不生效、`io_uring WAITID` 不接作业事件（只有 `wait4`/`waitid` 接）、`kill(-1)` 仍 `-ESRCH`。
7. **覆盖率并集口径**：13 档并集不含 `linuxabioff`，ARM 两档仍低；基线 97.60 不变、禁 `--update`。

## 2. 判据（正向 + 反假绿）

1. **目录游标 64 位（全档，`t_t90` A 组）**：打开目录 fd 后 `lseek(fd, 4294967296, SEEK_SET)` 回 `4294967296` 且 `lseek(fd, 0, SEEK_CUR)` 同值；`lseek(fd, -1, SEEK_SET)` `-EINVAL`；`lseek(fd, LLONG_MAX, SEEK_SET)` 回 `LLONG_MAX`；`lseek(fd, 1, SEEK_END)` `-EINVAL`、`lseek(fd, -1, SEEK_END)` 回 `LLONG_MAX-1`、`lseek(fd, 0, SEEK_END)` 回 `LLONG_MAX`；游标在 `LLONG_MAX` 时 `getdents64` 回 0；正常列目录 `d_off` 严格递增且游标随读取推进、`SEEK_SET 0` 后可重读。
2. **socket 凭证（SOCKET 档，`t_t90` B 组）**：`setsockopt(SOL_SOCKET, SO_PASSPIDFD)` `optlen<4` `-EINVAL`、`NULL` `-EFAULT`、置 1 后 `getsockopt` 回 1、置 0 后回 0（两端独立）；`SO_PASSPIDFD` 截断（len=2 回 n=2）；`SO_PEERPIDFD` `lenp==0` `-EFAULT`、`len<0` `-EINVAL`、`len=0` 回 0 且 len 写回 0、不新分配 fd、`len=4 val==0` `-EFAULT`、`len=4` 回 0 且 len=4 且值为新 fd（`F_GETFL` 可读）；`SO_PEERSEC` `-ENOPROTOOPT`；`SO_PEERGROUPS` `lenp==0` `-EFAULT`、`len<0` `-EINVAL`、`len<4` 写回 len=0 回 `-ERANGE`、`len=4 val==0` `-EFAULT`、`len=4` 回 0 且 len=0。
3. **`SA_RESTART`（全档，`t_t90` A 组；FORK 档控制 `g_restart_rc`）**：装带 `LX_SA_RESTART` 的用户 handler 并挂起该信号时：睡眠类（`nanosleep`）回 `-EINTR`（不重启）；非黑名单的 `read` 空管道（返回 `-EINTR`、`read` 不在黑名单）在 `g_restart_rc=0` 时不写 ret（`ret_written==0`、`g_block_calls` 不增、handler 被建立 `c->reg[T_UREG_ERA]==T_HANDLER`）；`g_restart_rc=-1` 时回 `-EINTR`；无 `SA_RESTART` handler、`SIG_DFL`/`SIG_IGN` 时回 `-EINTR`。
4. **ptrace 子集（FORK 档，`t_t90` C 组）**：非 tracer/未跟踪 `-ESRCH`；`GETSIGMASK` `addr!=8` `-EINVAL`、`data==0` `-EFAULT`、读回 8 字节低 4 位=目标 `sig_blocked` 高 4 位 0；`SETSIGMASK` 写含 `SIGKILL`/`SIGSTOP` 位后被清掉其余保留回 0 并回读一致；`GETSIGINFO` `data==0` `-EFAULT`、停点默认 `si_signo==stop_sig`；`SETSIGINFO` 写 128B 后回读原样且 `sinfo_set` 生效；`GETEVENTMSG` `data==0` `-EFAULT`、否则回 0 且写回 0；`SECCOMP_GET_FILTER`/`SECCOMP_GET_METADATA` `-EACCES`；`t77_basic` `unsup[]` 缩减为 17 项仍全部 `-EOPNOTSUPP`。
5. **作业控制（FORK 档，`t_t90` C 组）**：子任务挂起 `SIGSTOP` 后进入任一 syscall，`g_restart_rc=0` 时 `s_job[child-1].stopped==1` 且 `g_block_calls` 增 1；父 `wait4(child, &st, WUNTRACED|WNOHANG)` 回 child 且 `st==(19<<8)|0x7F`，再次 `wait4` 回 0（不重复上报）；不带 `WUNTRACED` 回 0；发 `SIGCONT` 后 `stopped==0`、`cont_pending==1`；`wait4(..., WCONTINUED|WNOHANG)` 回 child 且 `st==0xFFFFu`，再查 `cont_pending==0`；`waitid(P_PID, child, info, WSTOPPED|WNOHANG|WEXITED)` 报 `si_code==CLD_STOPPED(5)`、`si_status==19`；`WCONTINUED|WNOHANG` 报 `si_code==CLD_CONTINUED(6)`、`si_status==18`；停止中发 `SIGKILL` 清 `stopped`/`cont_pending` 并唤醒；`g_restart_rc=-1` 时停信号不置 `stopped`、`s_sig_stop_ignored` 增加、syscall 正常返回；无停信号的普通进程 `wait4 WCONTINUED` 回 0；reset/exit 清 `s_job`。
6. **反假绿**：断言检查真实返回值、错误码、fd 号、结构字段（`d_off`、`si_signo`/`si_code`/`si_status`、`F_GETFL`）、状态记录（`ret_written`、`g_block_calls`/`g_wake_calls`、`s_job`/`s_sig_stop_ignored` 读数、`dir_off` 回读），不是只看函数被调用；`make build` + QEMU 真机档走 `linux_abi_gate.py`。
7. **不造假与最小改动 / 构建门禁 / 文档**：改动限于 `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、本判据文档与索引/限制/路线图/ABI 文档；不碰 17 个用户 WIP 与未跟踪 `"\357\200\201"`；门禁在全部改动完成后统一多核复跑（`linux_abi_gate`/`warn_gate`/`icount_stack_gate`/`format_gate`/`coverage_gate --jobs 8`/13 档并集/全量 `ci_gate.py --jobs 8 --timeout 2400`），基线 97.60 不变、禁 `--update`；逐文件 `git add`，提交推送 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：上述 5 类语义欠账生产实现（目录游标 64 位；socket 凭证四选项；`SA_RESTART` 重启判定；ptrace 7 项；作业控制停/继续与上下报）。
- `kernelsrc/tests/test_linux_abi_host.c`：对应 `t_t90` 断言（A 全档 / B SOCKET 档 / C FORK 档）与 `t77_basic` `unsup[]` 缩减。
- `docs/已知限制.md`/`docs/已知限制.en.md` T90 行；`docs/Linux二进制100%兼容-口径与路线图.md` §3 读数、§3.2 对应行、§4 T90 批行、§7 读数串；`docs/Linux可执行文件兼容-系统调用ABI.md/.en.md` 对应口径。
- §4 记录实现附记、门禁读数与未覆盖行核对。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

全部改动完成后统一多核复跑门禁；下面只记落地结果与实测读数，不改 §2 判据数值。

### 4.1 实现与测试落地

- **生产实现**（`kernelsrc/src/arkrtos_linux_abi.c`，+714/-38 行；`kernelsrc/include/arkrtos_linux_abi.h` +13 行）：
  1. **目录游标 64 位（全档）**：`lx_ofd_t` 增独立字段 `unsigned long long dir_off`，`getdents64` 与 `lseek`/`llseek` 的目录分支改为读/写 `dir_off`，`SEEK_SET`/`SEEK_CUR`/`SEEK_END` 以 `LLONG_MAX` 为目录尾且 `off>0` 的 `SEEK_END` 拒绝（`-EINVAL`），不再受 32 位 `off` 与 0xFFFFFFFF 上限约束；普通文件/管道仍走原 `off`。
  2. **socket 凭证四选项（SOCKET 档）**：常量 `LX_SO_PEERSEC(31)`/`LX_SO_PEERGROUPS(59)`/`LX_SO_PASSPIDFD(76)`/`LX_SO_PEERPIDFD(77)`；`lx_sp_t` 增 `passpidfd` 位；新增 `lx_pidfd_new_for(pid)` 复用 `lx_pidfd_open` 建槽（空槽满 `-ENFILE`、`lx_fd_install` 失败回滚）；`lx_sp_op_local` 实现 `SO_PASSPIDFD`（setsockopt/getsockopt 与 `SO_PASSCRED` 同判序）、`SO_PEERPIDFD`（`lenp`/`len`/`val` 判序 + 分配 pidfd + 小端截断写出 + 拷贝失败经 `lx_fd_find` + `lx_fd_release` 回滚 fd）、`SO_PEERSEC` 恒 `-ENOPROTOOPT`、`SO_PEERGROUPS` 判序（`len<4` 写回 len=0 回 `-ERANGE`、成功写回 len=0）。
  3. **`SA_RESTART`（全档）**：`LX_SA_RESTART(0x10000000)`；新增 `lx_restart_blocked(num)` 27 条睡眠/等待类黑名单与 `lx_sig_restart_want()`（取 pending 最低未屏蔽信号，`SIG_IGN`/`SIG_DFL` 跳过，用户 handler 带 `SA_RESTART` 才返回 1）；`lx_finish` 在 `rc == -LX_EINTR` 且非黑名单、非 ptrace 停点、`lx_sig_restart_want()!=0` 时调 `arkrtos_port_svc_restart`，成功则不写 ret 直接投递信号并返回由入口重放，端口不支持时保持 `-EINTR`。
  4. **ptrace 7 项子集（FORK 档）**：`lx_ptrace_t` 增 `sinfo[LX_SIGINFO_BYTES]`/`sinfo_set`（`lx_pt_clear` 清位）；`lx_ptrace` 从 unsup 24 项移出 7 项单独实现——`GETSIGMASK`/`SETSIGMASK`（`addr!=8` `-EINVAL`、`data==0` `-EFAULT`、8 字节低 4 位 `sig_blocked` 高 4 位 0；SET 清 `SIGKILL`/`SIGSTOP` 位）、`GETSIGINFO`/`SETSIGINFO`（128B 存取与 `sinfo_set`）、`GETEVENTMSG`（写 0）、`SECCOMP_GET_FILTER`/`SECCOMP_GET_METADATA`（`-EACCES`）；其余 17 项仍 `-EOPNOTSUPP`。
  5. **作业控制（FORK 档）**：新增 `lx_job_t` 与 `s_job[]`；`lx_job_stop`（临界区置 `stopped/stop_sig/reported/cont_pending/entry_resume/resume_rc`，restart 成功阻塞当前 syscall，失败回滚）；`lx_sig_pick` 对 `SIG_DFL` 的 `SIGSTOP` 走作业停住；`lx_job_entry` 在 `arkrtos_linux_abi_try` 入口处理停住重放与 `entry_resume` 写回；`lx_sig_send` 跨任务路径对停住目标处理 `SIGCONT`（清 `stopped/reported` 置 `cont_pending` 唤醒）与 `SIGKILL`；`lx_wait4` 在 `WUNTRACED`/`WCONTINUED` 下报 `(stop_sig<<8)|0x7F` / `0xFFFF`；`lx_waitid` 报 `CLD_STOPPED(5)`/`CLD_CONTINUED(6)` 并按 `WNOWAIT` 决定是否消费；`on_task_exit`/`reset` 清 `s_job`。
- **测试落地**（`kernelsrc/tests/test_linux_abi_host.c`，+1027/-3 行）：新增 `t_t90` 分组（A. 全档目录游标 64 位、`SA_RESTART` 与黑名单；B. SOCKET 档 socket 凭证四选项；C. FORK 档 ptrace 7 项与作业控制全链路）并同步 `t77_basic` `unsup[]` 缩减为 17 项。补测两处：① SOCKET 档以 `PIPE2` 填满 fd 表后调 `SO_PEERPIDFD` 触发 `lx_fd_install` 失败回滚（覆盖 `lx_pidfd_new_for` 回滚 4 行），关 fd 后连续两次成功验证槽位未泄漏；② FORK 档停住状态下再进系统调用，入口重放端口成功后继续睡、不写回（覆盖 `lx_job_entry` 停住重放成功路径 3 行）。

### 4.2 门禁与覆盖率

- **13 档覆盖率并集**（8 线程重采集）：`inst=23119 ex=22618 uncovered=501 pct=97.8330%`（T89 读数 22305/22797=97.8418% 之后新增 T90 行 + 补测；基线 97.60 不变、未 `--update`）。分档：`linuxabi` 91.59%、`linuxabifork` 93.07%、`linuxabi64` 91.69%、`linuxabifutex` 94.12%、`linuxabifilemap` 91.75%、`linuxabiselect` 94.55%、`linuxabisocket` 97.30%、`linuxabi64sock` 96.90%、`linuxabisched` 91.76%、`linuxabiarm` 10.16%、`linuxabiarmfilemap` 10.06%、`linuxabisigio` 91.69%（`linuxabioff` 无 gcov，按既有口径排除）。
- **单门禁（全部改动完成后串行复跑，不并发以免共用构建目录假红）**：`format_gate.py` **rc=0，739 own files clean**；`warn_gate.py` **rc=0，322 个宿主可编 TU 零告警**；`linux_abi_gate.py` **14 passed, 0 failed，LINUX-ABI-GATE OK**；`icount_stack_gate.py` **10 passed, 0 failed，ICOUNT-STACK-GATE OK**；`coverage_gate.py --jobs 8` **COVERAGE-GATE OK（83 个模块；`arkrtos_linux_abi` 97.83%，基线 97.60%）**。
- **全量 `ci_gate.py --jobs 8 --timeout 2400`**：**141 passed / 2 failed / 0 skipped**（本地档）；141 项含 `linux-abi-host`（12633 checks, 0 failed）/`fork`/`warn-clean`/`coverage-host`/`icount-stack`/`doc-index`/`format`/`la32-mcu` 等全过。两项失败与 T89 同因、均为既有非本批回归：`api-doc`（17 个用户 WIP 致 `docs/api/Ark RTOS API参考.md` stale）、`imx6ul-linux`（用户 WIP 串口输出交错断行）。不宣称全绿，不动用户 WIP。

### 4.3 本批新增未覆盖行清单与结构性证据

方法：`git diff -U0 -- kernelsrc/src/arkrtos_linux_abi.c` 取新增行集合，与 13 档并集未覆盖行求交。T90 新增 714 行中未覆盖 **10 行**（补测前 17 行；本轮补测覆盖 7 行：`8001–8004`、`12155–12157`），剩余逐行归类如下（全部为结构性不可达，无「忘了写用例」的余项）：

| 行号 | 函数 | 代码 | 结构性证据 |
|---|---|---|---|
| 7992–7994 | `lx_pidfd_new_for` | FORK 分支 `s_pidfd[oi].generation = ...` | 仅 `ARKRTOS_USE_LINUX_FORK==1` 档编译，且唯一能在 13 档矩阵中调到的入口是 `SO_PEERPIDFD`（socketpair 路径）。13 档矩阵里唯一 FORK 档 `linuxabifork` 未开 `ARKRTOS_USE_LINUX_SOCKET`（socketpair 不可用），唯一开 SOCKET 的档 FORK 关，走 `#else` 的 `generation = 0u`（8005）；不修改 `tools/coverage_gate.py` 的档位宏矩阵就无法构造 FORK+SOCKET 联合档。 |
| 8248 | `lx_sp_op_local` | FORK 分支 `rslot = lx_proc_find(...)`（`SO_PEERPIDFD` 拷贝失败回滚） | 同上：该行只在 FORK 档编译，而 FORK 档（`linuxabifork`）无 SOCKET、到不了 socketpair 的 `SO_PEERPIDFD` 拷贝失败回滚路径；SOCKET 档 FORK 关，编入的是 8250 的 `lx_proc_cur()` 分支。回滚逻辑由 `PIPE2` 填满 fd 表 + `SO_PEERPIDFD` 的补测在 SOCKET 档覆盖（8001–8004）。 |
| 11473 | `lx_job_stop` | `if((tid <= 0) \|\| (tid > ARKRTOS_TASK_MAX_NUM)) return 0u;` | 防御性入口校验：`lx_job_stop` 只在 `lx_sig_pick`（投递路径）被调用，真实系统调用路径上 `arkrtos_current_task_id` 恒为 `1..ARKRTOS_TASK_MAX_NUM`；越界任务号没有公开注入钩子。 |
| 14633 | `lx_seek_core` | DIR 分支 SEEK_CUR `if(cur < (-0x7FFFFFFFFFFFFFFFLL - 1) - off) return -LX_EINVAL;` | 不变式不可达：`cur` 取自 `dir_off`（`unsigned long long` 转 `long long`），而 `dir_off` 只写 `(unsigned long long)base` 且各分支在 `base<0` 时已回 `-EINVAL`、`SEEK_END` 的 `off>0` 已拒绝，故 `cur` 恒在 `[0, LLONG_MAX]`；`off<0` 时右侧为负，`cur < 负数` 永假。 |
| 24842 | `lx_ptrace` (`GETSIGMASK`) | `if(tslot < 0) return -LX_ESRCH;` | `lx_ptrace` 入口已校验 `(pid<=0)\|\|(pid>MAX)\|\|task_table[pid-1].status==INVALID\|\|(lx_proc_find(pid)<0)` → `-LX_ESRCH`；同一调用内 `lx_proc_find(pid)` 结果不会为负，switch 内重复检查不可达。 |
| 24871 | `lx_ptrace` (`SETSIGMASK`) | `if(tslot < 0) return -LX_ESRCH;` | 同上（入口已判型）。 |
| 24918 / 24922 | `lx_ptrace` (`GETSIGINFO`) | `if((int32)d->code == LX_SI_POLL_IN)` 内的 BAND / FD 写入 | `LX_SI_POLL_IN` 只由 `lx_async_notify_pipe` 经 `lx_sig_detail` 写入，而该函数整体在 `#if ARKRTOS_USE_LINUX_SIGIO == 1` 下编译；`lx_ptrace` 只在 FORK 档编入，13 档矩阵中 FORK 档 `linuxabifork` 未开 SIGIO，SIGIO 档 `linuxabisigio` 未开 FORK 不编 `lx_ptrace`（JSON 覆盖数据验证 24918/24922 只在 `linuxabifork` 实例化），两条件不可同时在标准 13 档成立。 |

### 4.4 随语义同步更新的夹具、头文件与索引

- 测试夹具：`t_t90` 内的 `T90_*` 缓冲区偏移常量、`T90_SA_RESTART`/`T90_SO_*`/`T90_CLD_*`/`T90_P_PID` 常量与 `calln5` 调用，全部按 `ARKRTOS_USE_LINUX_SOCKET`/`ARKRTOS_USE_LINUX_FORK` 档位宏守卫（全档段不加守卫）。
- 头文件：新增 FORK 档观测钩子 `arkrtos_linux_abi_job_state(int32 task_id)`（位图 bit0 stopped/bit1 reported/bit2 cont_pending/bit3 entry_resume）与 `arkrtos_linux_abi_stop_ignored()`（停信号被忽略累计计数），关 ABI 档对应 0 宏；默认档零体积变化。
- 解析器/门禁：未改 `tools/coverage_gate.py`、`tools/linux_abi_gate.py`、`tools/ci_gate.py` 与基线文件；未 `--update`；门禁串行复跑。
- 索引：`docs/README.md`/`docs/README.en.md` 已记录 T90 判据文档条目（`73a6952`）；本文档 §4 按冻结后读数回填，不修改 §0–§3 判据数值。

### 4.5 与 WSL 差异 / 订正

- 语义对照口径仍为 WSL2 6.18 探针（`t90_probe1..8.c`）实测：目录游标上限、`SO_PEERPIDFD` 长度语义、`SO_PEERGROUPS` `-ERANGE` 判序、`SA_RESTART` 对睡眠类 syscall 不重启、`GETSIGMASK` 长度 `-EINVAL`、`SETSIGMASK` 对 `SIGKILL`/`SIGSTOP` 位静默清除、`GETEVENTMSG` 写 0、`SECCOMP_*GET` 回 `-EACCES`、`WCONTINUED`/`CLD_*` 状态字。
- 对 §2.3 字面的订正（不改 §2 冻结数值，仅记实测口径）：§2.3 写「无 `SA_RESTART` handler、`SIG_DFL`/`SIG_IGN` 时回 `-EINTR`」是简化说法，实测实现语义为——`SIG_IGN` 被吞后不打断（挂起后阻塞读继续走重放/挂起路径）；`SIG_DFL`（如 `SIGUSR1`）在 `kill` 返回路径退出记账；用户 handler 投递后入口 `a0`=信号号（10）；`SA_RESTART` 判定先跳过低位 `SIG_IGN`/`SIG_DFL` 再按高位用户 handler 判定（对应 `lx_sig_restart_want`）；`PTRACE_INTERRUPT` 停点 `stop_sig=SIGTRAP(5)`；补测用 `PIPE2` 填满 fd 表覆盖 `lx_fd_install` 失败回滚。
- 已知差异（与 §1.2 一致，实测后未改口径）：① ptrace 仍有 17 项 `-EOPNOTSUPP`，`GETEVENTMSG` 恒 0，`SECCOMP_GET_*` 恒 `-EACCES`；② `SO_PEERSEC` 恒 `-ENOPROTOOPT`、`SO_PEERGROUPS` 成功长度 0、pidfd 受 `LX_PIDFD_MAX=2` 约束；③ `SA_RESTART` 仅端口支持 restart 且在非 ptrace 停点时生效、黑名单 27 号不重启；④ 作业控制只有 `SIGSTOP`/`SIGCONT`/`SIGKILL` 三条路径、无终端停止语义；⑤ 目录 `SEEK_END` 固定以 `LLONG_MAX` 为尾；⑥ `fanotify` 挂载载荷、`memfd_secret` 硬件级保密、`userfaultfd` 缺页事件源、21 行 `s_lx_unsup[]`、`seccomp` 对自有 SVC 入口不生效、`io_uring WAITID` 不接作业事件、`kill(-1)` 仍 `-ESRCH` 等结构性不可兑现项维持。


## 5. 后续订正（T92）

本节只记录后续批次对旧口径的订正，不改上方冻结判据数值。

- **§1.2 第 4 条作业控制**：「只有 `SIGSTOP`…无 `SIGTSTP`/`SIGTTIN`/`SIGTTOU` 终端停止语义」已过时：T92 起 `SIGTSTP`(20)/`SIGTTIN`(21)/`SIGTTOU`(22) 在 FORK 档默认动作同样经 `lx_job_stop` 停住（`WSTOPSIG` 为对应信号），`SIGCONT` 清除目标与本任务未决停止位 19..22（阻塞 pending 的停止信号被丢弃）；仍为进程级、仍无 tty job control 源（不自动发 `SIGTTIN`/`SIGTTOU`）。
- **§1.2 第 6 条与 §4.5 的 `kill(-1)`**：「`kill(-1)` 仍 `-ESRCH`」已过时：T92 起 FORK 档 `kill(-1)` 广播给除自身与任务 1 外的存活任务（`sig==0` 做存在性探测），无目标才 `-ESRCH`；非 FORK 档行为不变，仍 `-ESRCH`（不冒充广播）。

## 6. 后续订正（T94）

本节只记录后续批次对旧口径的订正，不改上方冻结判据数值。

- **§1.1 socket 凭证选项的「其余非 `PASSCRED` 仍 `-ENOPROTOOPT`」**：自 T92/T94 起 socketpair 端点与未连接/监听命名 `AF_UNIX` fd 支持扩展后的 `SOL_SOCKET` 选项白名单（T92 常用项、T93 低水位/超时、T94 完整面），不再一律 `-ENOPROTOOPT`；未连接命名 `AF_UNIX` fd 上的 `SO_PEERSEC`/`SO_PEERCRED`/`SO_PEERGROUPS`/`SO_PEERPIDFD` 自 T94 起返回 `-ENOPROTOOPT`（T90 的 socketpair 路径口径保留不变）。
- **ABI 文档旧句「`setsid` 不区分是否已是组长」**：T94 起 `setsid()` 对进程组长（`pgid == self`）返回 `-EPERM(1)`，非组长行为不变。
