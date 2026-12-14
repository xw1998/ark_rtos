# T32：pselect6/epoll_pwait 临时信号掩码与 recvmmsg 超时（选型与判据，起批前冻结）

日期：2026-12-14　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

号表已经 100%（327/327），这批判的是三处**借 `-ENOSYS` 逃避真语义**的地方：
`pselect6` 第 6 参（`sigset_argpack` 临时信号掩码）、`epoll_pwait`/`epoll_pwait2`
的 `sigmask + sigsetsize`，以及 `recvmmsg`/`recvmmsg_time64` 的非零 `timeout`
（含 `MSG_WAITFORONE` 与剩余超时写回）。前两处本层已有 `ppoll`/`rt_sigsuspend`
共用的 `lx_ss_arm`/`lx_ss_restore` 机制，只差按 Linux 判序把参数接上；第三处按
`net/socket.c` 的 `__sys_recvmmsg` + `do_recvmmsg` 真语义实现——注意它与常见
误解相反：**timeout 不打断第一条阻塞 recv**，只在每条报文到手后判剩余。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（判据永远是 §2 那四条，这张表只排期）

| 候选 | 现状 | 本批判定 | 理由（对着内核源码） |
|------|------|---------|--------------------|
| `pselect6`(72) / `pselect6_time64`(413) 第 6 参 | `sptr != 0` → `-ENOSYS` | **改（真实现）** | `fs/select.c`：`SYSCALL_DEFINE6(pselect6, ...)` 先 `get_sigset_argpack(&x, sig)` 从第 6 参读 `struct sigset_argpack { sigset_t __user *p; size_t size; }`（两个指针宽度字段，读失败 `-EFAULT`，`sig==NULL` 时 `x={NULL,0}`）；`do_pselect` 在解析 timespec 之后调 `set_user_sigmask(x.p, x.size)`。`set_user_sigmask`（`kernel/signal.c`）：`if (!umask) return 0;`（**p 为 NULL 时忽略 size**）、`if (sigsetsize != sizeof(sigset_t)) return -EINVAL;`（内核 `sigset_t`=8 B，与本层 `LX_SIGSET_BYTES=8` 一致）、`copy_from_user` 失败 `-EFAULT`，然后换掩码并记 `saved_sigmask` |
| `epoll_pwait`(255) / `epoll_pwait2`(441) 的 `sigmask` + `sigsetsize` | `sigmask != 0` → `-ENOSYS`；`sigsetsize`(ARG 5) 未读 | **改（真实现）** | `fs/eventpoll.c` `SYSCALL_DEFINE6(epoll_pwait, epfd, events, maxevents, timeout, sigmask, sigsetsize)`：**先** `set_user_sigmask(sigmask, sigsetsize)`（失败直接返回），再 `do_epoll_wait`，最后 `restore_saved_sigmask_unless(error == -EINTR)`；`epoll_pwait2` 同形（ARG 3 从 int 毫秒换成 timespec 指针，后两参位置不变） |
| `recvmmsg`(243) / `recvmmsg_time64`(417) 非零 `timeout` | 非零 → `-ENOSYS` | **改（真实现）** | `net/socket.c`：`__sys_recvmmsg` 先 `get_timespec64`（失败 `-EFAULT`，**先于 fd 检查**）；`do_recvmmsg` 里 `poll_select_set_timeout` 校验（负/`nsec>=1e9`/溢出 → `-EINVAL`）**后**才 `sockfd_lookup_light`；循环内**直接用原 flags 阻塞第一条 recv**（`flags & ~MSG_WAITFORONE`），每条收到后 `*timeout = end_time - now`，`tv_sec<0` 清零并 break、`sec==0&&nsec==0` 也 break；收到 ≥1 条后 `__sys_recvmmsg` 把剩余 `timeout` 写回用户指针，写回失败返回 `-EFAULT`（覆盖条数）。Linux 5.10 与 7.3 两版源码这段一致 |
| `MSG_WAITFORONE`(0x10000) | 未定义、未识别（被当未知 flag 放过） | **一并做** | 同一函数里的小分支：`if (flags & MSG_WAITFORONE) flags |= MSG_DONTWAIT;`（收到第一条后转非阻塞，有后续就继续收、没有就 `-EAGAIN` 停）。本层「后续条目不阻塞」已等价于该行为，本次只是把 flag 显式定义并处理，不再原样透传给内部 `recvmsg` |
| `splice`(76) / `tee`(276) 对 socketpair 端点 | 至少一端须是 `LX_FD_PIPE_R/W`，socketpair 端点 `-EINVAL` | **本批不做** | Linux `unix_stream_ops` 确实带 `.splice_read = unix_stream_splice_read` / `.sendpage`，但 T31 刚给 socketpair 每方向加了 SCM 控制消息队列（`s_pipe[pi].scm_*`），按字节经 `lx_sp_read` 抽走会绕过 SCM 消费边界，之后 `recvmsg` 会把旧 SCM 记录挂到错误的数据边界上。要做须同时消费/丢弃 SCM 记录，属新语义风险，留专门一批 |
| epoll 监控 socketpair 端点 | — | **不做（已可用）** | `lx_epoll_ctl` 不限制 fd kind（只查 `lx_sel_open`），`lx_sel_rd_ready`/`lx_sel_wr_ready` 已接 `lx_sp_rd_ready`/`lx_sp_wr_ready`，epoll_wait 复用这两个谓词——天然可用，不是新实现 |
| `io_uring`(425/426/427) 对 pipe/socket 端点 | 只接 FILE/MEMFD，其余 `-EOPNOTSUPP` | **不做** | T19 的同步内联完成模型与阻塞读语义冲突，保持现状 |
| 表态表 `s_lx_unsup[]` 25 条 | — | **不动** | T30 已逐条对内核源码核过（25 条一致 + `umount2`/`swapon` flags 判序） |

### 1.2 诚实边界（先说清楚不做什么）

1. **`sigset_argpack` 两个字段按目标 ABI 的指针宽度**：`LX_ABI_ILP32` 下 4+4 字节，LP64 下 8+8 字节（与 `msghdr`/`iovec` 同一套写法）；只读本层用户窗口，读失败 `-EFAULT`。
2. **`sigsetsize` 只认 8**：本层 `sigset_t` = `LX_SIGSET_BYTES` = 8 字节（掩码位图 64 位），与 Linux 内核 `sigset_t` 同宽。`sigmask == NULL` 时忽略 `sigsetsize`（Linux `if (!umask) return 0;`）；非 NULL 且 `sigsetsize != 8` → `-EINVAL`；拷贝失败 → `-EFAULT`。
3. **临时掩码复用 `lx_ss_arm`/`lx_ss_restore`**（ppoll / rt_sigsuspend 同一对）：同一任务同一时刻只有一份 armed；重放时 `armed` 已置，不会把旧掩码覆盖掉；**返回 `-EINTR` 之前先 restore**（本层「返回前复原，信号才能在返回路径投递」的口径；Linux 由 `restore_saved_sigmask_unless` 交给返回用户态的信号路径，用户可见结果等价：掩码已复原且拿到 `-EINTR`）。只有 `LX_RET_RETRY` 重放那一路保持 armed。
4. **pselect6 判序**：本层先读/校验 argpack（`-EFAULT` / `-EINVAL` / `-EFAULT`）并 arm，再走既有 `nfds` 上限与 timeout 解析；Linux 是 timspec 先于 `set_user_sigmask`。二者同时非法时 errno 可能不同（本层由 argpack 先答），这是有意的改动面控制，写死在这里。既有 `nfds > 1024` 在 timeout 之前的判序也是既有边界，本批不动。
5. **epoll_pwait / epoll_pwait2**：`sigmask` 处理移到函数最前，**先于 epfd 检查**（Linux `set_user_sigmask` 在 `do_epoll_wait` 之前）；`sigsetsize` 是 ARG 5，按 `unsigned long` 读（LP64 下 `size_t` 是 64 位）；`epoll_pwait2` 只是 ARG 3 是 timespec 指针，后两参位置不变；所有返回路径（含 EBADF/EINVAL/EFAULT/超时/就绪/infinite/EINTR/无重放端口 EAGAIN）都 restore，只有 `LX_RET_RETRY` 保持 armed。
6. **recvmmsg 的 `timeout` 校验与判序**：读取失败 `-EFAULT`（先于 fd 检查）；`sec<0`、`nsec<0`、`nsec>=1e9` → `-EINVAL`；`sec` 过大按 32 位毫秒上限 `0x7FFFFFFF` 钳住（`lx_ts_read` 同一条写法，防溢出成很短超时）。截止时刻在**第一次进入时算好并存入本任务槽**，重放时沿用不重算（Linux `end_time` 也是入口一次算好）。亚毫秒按毫秒向上取整到 1 ms（本层时钟分辨率 1 ms）。
7. **`timeout` 不打断第一条阻塞 recv**（Linux 源码与 man BUGS 同义）：第一条仍按原 flags 进入 `lx_recvmsg_core`（可重放），timeout 只在**每条收到之后**判剩余。没数据时照旧登记重放，不因为「超时到了」伪造返回。
8. **零值超时指针 = 第一条后就到期**：Linux `poll_select_set_timeout` 对 `{0,0}` 令 `end_time=0`，第一条收到后 `0 - now` 为负 → 清零并 break，返回 1 条并写回 `{0,0}`。`timeout == NULL` 才是「无超时收满 vlen」。T5 旧断言「零超时能收满两条」按此真语义改写。
9. **后续条目不阻塞（沿用 T5）**：本层 `i > 0` 一律 `may_block=0`；Linux 不带 `MSG_WAITFORONE` 且无超时/带未到期超时时，后续每条仍按原 flags 阻塞。这是 T5 已文档化的边界，本批不变。`MSG_WAITFORONE` 显式定义 `0x10000`，传给内部 recvmsg 前清掉，收到第一条后置 `LX_MSG_DONTWAIT`（有后续就继续收，没有就停）。
10. **剩余超时写回**：每条收到后算剩余并更新；收到 ≥1 条后返回前按同一 layout 写回用户指针，写回失败 → `-EFAULT`（覆盖条数）；一条都没收到则不写回（原样返回错误或 0）。`msg_len` 写失败：`got>0` 返回 got 并写回剩余；`got==0` 返回 `-EFAULT`（Linux `put_user` 后 break 的语义）。
11. **没有 `sk_err` 记录**：Linux 在收到 ≥1 条后遇错会把错误记到 `sock->sk->sk_err`（下次 `SO_ERROR` 读）；本层没有 sk_err 队列、`SO_ERROR` 恒 0（T23 口径），已收条数照常返回、错误如实不记。
12. **T5 的其余边界不动**：`vlen` 上限 1024、单条 2KB 拼接缓冲、`sendmsg` control `-EOPNOTSUPP`、`recvmmsg` 流式 0 字节即停（`rc==0 break`，Linux 对 0 字节报文仍计数继续，本层按 EOF 处理，既有边界）。

### 1.3 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_pselect6()`（约 20572 行，`if(sptr != 0ul) return -LX_ENOSYS;` 与函数头注释要改）、`lx_epoll_wait_core()`（约 21531 行，`sptr != 0` 分支与 `lx_epoll_pwait/pwait2` 21669/21674）、`lx_recvmmsg()`（约 11577 行，非零 timeout `-ENOSYS` 就在 11600 附近；`lx_sendmmsg()` 11527 行作对照）、`lx_ss_arm()`/`lx_ss_restore()`/`lx_ss_forget()`（3096/3112/3131 行）、`lx_ppoll()`（20761 行，restore 写法样板）、`lx_ulong_get()`（10835 行，指针宽度读样板）、`lx_tspec_read()`（16237 行）、`lx_ts_write()`（约 11990 行，按 layout 分三支的写法样板）、`lx_sock_load()`/`lx_sock_ctx_clear()`（8477/8456 行，超时截止槽要挂这里并在清理处一并清）、`LX_MSG_*` 宏（1028–1117 行）、`s_lx_unsup[]`（25852 行，本批不动）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t31()`（26065 行）之后接 `t_t32()`，主函数 `t_t31(&c);`（26659 行）后加 `t_t32(&c);`；要改的旧断言四处——7242 行「pselect6 带临时信号掩码回 -ENOSYS」、9302/9308 行「recvmmsg 非零超时如实回 -ENOSYS」（两条）、9322 行「recvmmsg_time64 零超时能收满两条」、16084 行「epoll_pwait sigmask != 0 → -ENOSYS」。
- 判据文档：`docs/Linux二进制100%兼容-口径与路线图.md` §3.2 的 `recvmmsg` 行（约 119 行）与 pselect6/epoll 相关边界行、§4 追加 T32 里程碑行。

## 2. 判据（起批前冻结，逐条机械可判）

### 2.1 正向判据

1. **宿主用例全绿**：`test_linux_abi_host` 新档 `t_t32()` 内所有断言通过；各档 checks 数只增不减；旧 `-ENOSYS`/零超时四处断言按 §2.1 第 2–9 条改写并在交付说明里点名。
2. **pselect6 第 6 参 argpack 判序**：`sptr` 落在窗口外 → `-EFAULT`；`{p=NULL, size=7}` → 成功（NULL 忽略 size）；`{p 有效, size=7}` → `-EINVAL`；`{p 落在窗口外, size=8}` → `-EFAULT`；argpack 两个字段按 `LX_ABI_ILP32`（4+4）与 LP64（8+8）各测一档。
3. **pselect6 临时掩码真生效**：当前 mask 为空、`kill(SIGUSR1)` 置 pending、调用 `pselect6(..., sig={屏蔽 SIGUSR1}, size=8, timeout=0)` → 返回 0（信号被临时屏蔽不打断）；调用后 `rt_sigprocmask` 查回 mask 为空（已复原）。
4. **pselect6 各返回路径都复原**：有就绪 fd 立即返回、`nfds>1024` `-EINVAL`、timeout 非法 `-EINVAL`、timeout=0 返回 0、阻塞重放（`LX_RET_RETRY` 期间 mask 仍是临时掩码，重放第二轮不覆盖旧掩码）、信号 pending 的 `-EINTR` 路径——逐条断言调用后 mask 已复原、且 EINTR 路径返回前已复原。
5. **`pselect6_time64`(413) 同**：argpack 布局相同、判序相同、掩码生效与复原相同。
6. **epoll_pwait `sigmask + sigsetsize`**：`sigmask=NULL` 且 `sigsetsize=7` → 成功（忽略 size）；`sigmask != NULL` 且 `sigsetsize=7` → `-EINVAL`；`sigmask` 落在窗口外 → `-EFAULT`；三者都先于 epfd 检查（坏 epfd + 坏 sigsetsize 答 `-EINVAL`/`-EFAULT` 而不是 `-EBADF`）。屏蔽期间 pending 信号不打断；就绪 / 超时 / `-EINTR` / `-EAGAIN` 返回后 mask 复原；阻塞重放期间保持临时掩码。
7. **epoll_pwait2(441) 同**：ARG 3 为 timespec、ARG 4 为 sigmask、ARG 5 为 sigsetsize，判序与复原同 ⑥。
8. **recvmmsg 非零 timeout 参数闸门**：`timeout` 指针落在窗口外 → `-EFAULT`（先于 fd 检查：坏 fd + 坏指针答 `-EFAULT`）；`sec=-1` → `-EINVAL`；`nsec=1000000000` → `-EINVAL`；合法非零 timeout 不再 `-ENOSYS`。
9. **recvmmsg timeout 判停与写回**：两条报文在队、`vlen=2`、`timeout=1s`、`DONTWAIT` → 返回 2 且剩余写回（`0 <= 剩余 <= 原值`）；只有一条报文 → 返回 1、剩余写回；报文耗尽且无 timeout 剩余 → 写回 `{0,0}` 并停；写回布局按号走（243 两个 long、417 两个 int64），FORCE64 档对 417 断言 16 字节布局。
10. **零值超时 ≠ 无超时**：`timeout=&{0,0}`、两条可用、`DONTWAIT` → 返回 1 并写回 `{0,0}`；`timeout=NULL` 同样两条可用 → 返回 2（旧「零超时收满两条」改此断言）。
11. **写回失败 `-EFAULT`**：`timeout` 指针可读不可写（窗口边界只留读）→ 收到 ≥1 条后返回 `-EFAULT`；一条都没收到时返回原错误/0 且不改写。
12. **`MSG_WAITFORONE`(0x10000)**：阻塞套接字无数据 + `MSG_WAITFORONE` → 第一条仍登记重放（`LX_RET_RETRY`，不写 a0）；一条数据在队 → 收 1 条后停（下一条 `-EAGAIN`）返回 1；两条数据在队 → 返回 2（第一条后转 DONTWAIT，能收就收）。
13. **timeout 不打断第一条阻塞**：阻塞套接字无数据 + 非零 timeout → 登记重放（不是立刻返回 0 / 不是立刻 `-EAGAIN`）；重放时沿用第一次算好的截止时刻（槽里 deadline 不变，重算即判据红）。
14. **覆盖率**：`coverage_gate.py` 的 `arkrtos_linux_abi` 并集 **≥ 97.60（基线只许上提，禁止 `--update`）**。
15. **子门禁**：`linux_abi_gate` 14 passed；`warn_gate` 零告警；全量 `ci_gate --jobs 1` **143 passed / 0 failed / 0 skipped**（`api-doc` 若 WIP 未落仍红须如实列出读数，不掩盖）；`icount-stack` 判据行读数不劣化、`-icount` 档零 FATAL。

### 2.2 反假绿（坏样本必须被判红）

1. 把 pselect6 的 `sptr != 0` 分支留着回 `-ENOSYS`，或只读 `p` 不读 `size`：判据 2/3 红。
2. 忽略 `sigsetsize`（不判 `!= 8`），或在 `sigmask==NULL` 时也报 `-EINVAL`：判据 2/6 红。
3. 漏掉某条返回路径的 restore（重放前就复原、或从不复原）：判据 4/6 红（mask 复原与重放保持各一条）。
4. 把 recvmmsg 的 timeout 实现成「立刻 DONTWAIT」或「到点返回 0 / 到点返回 EAGAIN」：判据 9/13 红。
5. 把零值超时当「无超时」继续收满 vlen：判据 10 红。
6. 剩余写回不按 layout 宽度铺（统一 `long long[2]`）：判据 9 在 ILP32/FORCE64 档红。
7. 改完 `coverage_gate` 掉到 97.60 以下：必须红（不许 `--update`）。

## 3. 实现要点（判序照内核，边界照 §1.2）

- **共用 argpack/临时掩码小函数**：`lx_sig_argpack_read(unsigned long usig, unsigned long *p_mask, unsigned long *p_size)` 用 `lx_ulong_get` 按目标指针宽度读两格（读失败 `-EFAULT`）；`lx_sig_temp_arm(unsigned long umask, unsigned long setsz, int32 me)` 照 `set_user_sigmask`：`umask == 0` 返回 0（忽略 setsz）；`setsz != LX_SIGSET_BYTES` → `-EINVAL`；`arkrtos_copy_from_user` 8 字节失败 → `-EFAULT`；`lx_ss_arm(me, mask)`。pselect6 与 epoll_pwait 共用。
- **pselect6**：函数开头把 `sptr != 0 → -ENOSYS` 换成 argpack 读 + `lx_sig_temp_arm`；之后**每个** `return` 前（`lx_sel_scan` 错、cnt>0、无任务身份、timeout 解析错、ms==0、截止到点、`-EAGAIN`）按 `armed` 补 `lx_ss_restore(me)`；只有 `LX_RET_RETRY` 保持 armed（与 ppoll 现有写法逐行对齐）。注意：`lx_sel_forget(me)` 不清 ss 状态，两个独立。
- **epoll**：`lx_epoll_wait_core` 里把 `sptr` 分支挪到函数最前，补读 `sigsetsize = (unsigned long)ARKRTOS_SVC_ARG(p_ctx, 5u)`，调用同一个 `lx_sig_temp_arm`；所有后续返回路径补 restore，`LX_RET_RETRY` 保持 armed。
- **recvmmsg**：
  - 宏：`#define LX_MSG_WAITFORONE (0x10000u)`（挨着现有 `LX_MSG_*`）。循环里 `fl = r[3] & ~LX_MSG_WAITFORONE`；`got >= 1 && (r[3] & LX_MSG_WAITFORONE)` 时 `fl |= LX_MSG_DONTWAIT`。
  - 超时校验：`lx_tspec_read(to, (layout!=0) ? LX_TS_W64 : LX_TS_NATIVE, &sec, &nsec)`；错→原样返回；`sec<0 || nsec<0 || nsec>=1000000000LL` → `-EINVAL`；换算 `ms` 向上取整、钳 `0x7FFFFFFF`（照 `lx_ts_read` 写法）。
  - 截止槽：`s_sockctx` 扩两个字段（`uint8 rmto_armed; uint32 rmto_deadline;`）或在同文件另开每任务数组；`lx_sock_load` 后若 `rmto_armed==0` 算 `deadline = now + ms` 并置位，重放沿用；`lx_sock_ctx_clear()` 里清零；本函数每个最终返回前清 armed。
  - 循环：`i==0` 允许 `may_block=1`（原样）；收到一条写回 `msg_len` 后 `got++`；若 `to != 0`：`rem = (int32)(deadline - now)`，`rem <= 0` 则记 `rem = 0` 并 break，否则继续（每次收到都更新 `rem` 供最后写回）；`rc==0` break 照旧（先算 rem 再 break）；`rc<0` 时 `got>0` 返回前写回 rem，再返回 got。
  - 写回：新增 `lx_tspec_write(unsigned long ua, uint8 layout, long long sec, long long nsec)`，按 `LX_TS_NATIVE`/`LX_TS_W32`/`LX_TS_W64` 三支各写两格（照 `lx_ts_write` 结构）；`got >= 1 && to != 0 && armed` 时写回 `rem/1000`、`(rem%1000)*1e6`，失败返回 `-EFAULT`。
- **C 语言口径**：内核里没有 `uint64` typedef，用 `unsigned long long`/`long long`；`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 是 CRLF-pure，改文件必须二进制读写并校验 `b.count(b'\n')==b.count(b'\r\n')`。
- **测试数据区**：`t_t32()` 的偏移避开 T31（`T31_* = 0x20000` 段）与既有 `T_*_OFF`；复用 `call6`/`sock_run`/`net_reset`/`g_ms`/`g_block_calls`/`ck_pending`/`fresh` 等已有夹具。

## 4. 交付物与门禁

| 交付物 | 内容 |
|--------|------|
| 内核 | `kernelsrc/src/arkrtos_linux_abi.c`：argpack 读 + `lx_sig_temp_arm`、pselect6 全路径 restore、epoll_pwait/pwait2 sigmask+sigsetsize 前置处理、`recvmmsg` 非零 timeout 判停/写回、`MSG_WAITFORONE`、截止槽与清理 |
| 用例 | `kernelsrc/tests/test_linux_abi_host.c`：`t_t32()`（§2.1 第 2–13 条逐条断言）+ 四处旧断言按真语义改写 |
| 文档 | 本文；`口径与路线图.md` §3.2/§4；`docs/README.md` 与 `README.en.md` 索引 |
| 门禁 | 宿主各档（含 FORCE64/FORCE32）+ `linux_abi_gate` + `coverage_gate`（禁 `--update`）+ `warn_gate` + 全量 `ci_gate --jobs 1` + `icount-stack` |

## 5. 本批不做（保持表态，理由在 §1.1）

`splice`/`tee` 对 socketpair 端点（T31 SCM 队列与字节流消费边界耦合，留专门一批）、`io_uring` 的 pipe/socket 读写、命名 socket、`SO_PASSCRED`/`SO_PASSPIDFD` 自动补凭证、AF_INET 的 control 消息、表态表 25 条（T30 已核）、epoll ET 细化、`ppoll` 既有限制（`LX_PPOLL_MAX=64` 等）不动、`recvmmsg` 后续条目阻塞（沿用 T5 边界）。
