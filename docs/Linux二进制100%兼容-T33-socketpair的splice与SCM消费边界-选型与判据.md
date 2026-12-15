# T33：socketpair 的 splice 与 SCM 消费边界（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

号表已经 100%（327/327），T31 刚给 socketpair 每条方向管道加了 SCM 控制消息旁表，
T32 文档把 `splice` 对 socketpair 的 `-EINVAL` 留作「专门一批」——就是这一批。
Linux 上 `unix_stream_ops.splice_read = unix_stream_splice_read`，所以
**`splice(socketpair STREAM → pipe)` 必须能搬字节**；关键不在搬运本身，而在
Linux 用 `state.msg == NULL` 走 `unix_stream_read_generic`：被读到的 `SCM_RIGHTS`
记录会被 detach 后在末尾 `scm_destroy` 丢掉（fd 引用归还、不交付给任何 recvmsg），
且遇到带 fd 的 skb 读完那一条就 `break`。本批按这个真语义接线，并反向钉住
DGRAM/SEQPACKET、pipe→socket、`tee`、`vmsplice` 的 `-EINVAL`/`-EBADF` 判定。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（判据永远是 §2 那四条，这张表只排期）

| 候选 | 现状 | 本批判定 | 理由（对着内核源码） |
|------|------|---------|--------------------|
| `splice`(76) 的 `socketpair(SOCK_STREAM)` 端点当入端 → 管道写端 | 入端白名单只认 `LX_FD_PIPE_R`/`FILE`/`MEMFD`，socketpair 端点 `-EINVAL` | **改（受限真实现）** | `net/unix/af_unix.c`：`unix_stream_ops.splice_read = unix_stream_splice_read`，进 `unix_stream_read_generic()`，`state.msg == NULL`、`state.flags` 仅可能带 `MSG_DONTWAIT`（`sock->file->f_flags & O_NONBLOCK \|\| flags & SPLICE_F_NONBLOCK`）；入口 `if (unlikely(*ppos)) return -ESPIPE;`。读循环里 `chunk = min(unix_skb_len(skb)-skip, size)` 交给 `unix_stream_splice_actor`，消费后若 `UNIXCB(skb).fp` 非空则 `unix_detach_fds(&scm, skb)`，skb 读完 `if (scm.fp) break;`，函数末尾 `if (state->msg) scm_recv_unix(...) else scm_destroy(&scm);`——即 **SCM_RIGHTS 的 fd 引用被归还（丢弃）、不交付**，且**遇到带 fd 的报文读完就停**。EOF（`RCV_SHUTDOWN`/对侧关）回 0；无数据且非阻塞 `-EAGAIN`；等待中被信号打断 `-EINTR`；目标管道满按管道语义阻塞/短写 |
| `splice`(76) 的 `socketpair(SOCK_DGRAM/SOCK_SEQPACKET)` 端点当入端 | `-EINVAL` | **保持 `-EINVAL`（判据钉住）** | `unix_dgram_ops` 与 `unix_seqpacket_ops` 都没有 `.splice_read`；`net/socket.c` 的 `sock_splice_read()` 在 `!sock->ops->splice_read` 时直接 `-EINVAL`。本层不是"没实现"，是 Linux 也不支持 |
| `splice(pipe → socketpair)`（socketpair 当出端） | `-EINVAL`（出端白名单不含） | **保持 `-EINVAL`（判据钉住）** | `socket_file_ops` 没有 `.splice_write`；`fs/splice.c` 的 `splice_pipe_to_file()` 在 `!out->f_op->splice_write` 时 `-EINVAL` |
| `tee`(77) 对 socketpair | `-EINVAL` | **保持（判据钉住）** | `fs/splice.c` `SYSCALL_DEFINE4(tee)` 要求两端 `get_pipe_info()` 都非空，否则 `-EINVAL`；socket 永远不是管道 |
| `vmsplice`(75) 对 socketpair | `-EBADF` | **保持（判据钉住）** | `vmsplice` 只认管道写端（`get_pipe_info()` 失败即 `-EBADF`） |
| `splice` socket 入端带显式 `off_in` | 现状因 kind 被拦统一 `-EINVAL` | **改判序** | `SYSCALL_DEFINE6(splice)` 对 `off_in != NULL` 先 `copy_from_user` 一个 `loff_t`（失败 `-EFAULT`）得到 `offset`，再进 `unix_stream_splice_read(sock, &offset, ...)`：`*offset != 0` → `-ESPIPE`；`*offset == 0` → 正常搬（且 socket 没有 f_pos 可回写，偏移保持 0） |
| `splice` 管道端带显式偏移 `-EINVAL` | 既有 T8 边界 | **不动** | T8 已文档化（Linux 对 `off_out` 回 `-ESPIPE`），本批不顺手改旧口径，避免牵动既有断言 |
| `splice` 从 `memfd`/真文件/管道出发的既有路径 | T8 已实现 | **不动** | 只放宽入端 kind 并加 socket 分支，既有分支逐行保留 |
| `sendmsg` 的 `SCM_CREDENTIALS` 在 splice 消费时 | 本层只校验、不进 SCM 队列（`lx_scm_push` 只收 `nfd>0`） | **不动** | Linux splice 的 `state.msg == NULL` 对凭证同样直接丢弃、不报错；用户可见结果一致，不为它新建队列 |
| `io_uring`(425/426/427) 对 pipe/socket | 只接 FILE/MEMFD，其余 `-EOPNOTSUPP` | **不做** | T19 同步内联完成模型与阻塞读冲突，维持现状 |
| 表态表 `s_lx_unsup[]` 25 条 | — | **不动** | T30 已逐条对内核源码核过 |
| 命名 socket、`SO_PASSCRED`/`SO_PASSPIDFD`、AF_INET control | — | **不做** | T31/T32 已列，保持 `-ENOTSOCK`/`-ENOPROTOOPT`/`-EOPNOTSUPP` |

### 1.2 诚实边界（先说清楚不做什么）

1. **只有 `SOCK_STREAM` socketpair**（匿名 `AF_UNIX` 对）；DGRAM/SEQPACKET 与 AF_INET 侧不改，`-EINVAL`/`-ENOTSOCK` 照旧。
2. **不是零拷贝**：沿用 T8 的 `LX_IO_CHUNK` 内核缓冲中转——单地址空间没有可借的 DMA 通道，硬说零拷贝就是假读数。
3. **本层 STREAM 是字节流、没有 skb 边界**：没有 SCM 记录锚定时，一次 `splice` 可跨多次 `send` 读满 `min(len, 管道可读字节, 目标管道空位)`（Linux 会跨无 fp 的 skb 循环，结果等价）；**有 SCM 记录时以记录的 `remain` 当报文边界**：本次最多读到队首记录覆盖的报文尾，且若该记录带未交付的 fd，读完（或读满 `len` 触到）那一段后立即停（镜像 `if (scm.fp) break;`）。已交付过 fd 的记录（`delivered==1`）不触发停。
4. **SCM 丢弃时机**：只要消费的字节触到一条带未交付 fd 的记录（哪怕只读了该报文的前几个字节），就立刻把记录里钉的 fd 引用逐个 `lx_scm_ref_dec` 归还（镜像 Linux 读到带 fp 的 skb 即 `unix_detach_fds` 并在末尾 `scm_destroy`），记录置 `delivered=1`、`nfd=0`，`remain` 按已消费字节递减；`remain` 归零才把记录从队首挪走。因此后续 `recvmsg` **不会**把被 splice 丢掉的 fd 再交付出来，也不会把下一条消息的 fd 错挂到这条的剩余字节上。
5. **锁引用顺序**：先写目标管道、更新两条管道的 head/tail/count 与 SCM 记录的 `remain`/`delivered`（必要时 `lx_scm_drop_front`），再把收集到的快照逐个 `lx_scm_ref_dec`；还引用可能释放管道（含 `lx_scm_flush_pipe`），所以释放后不得再解引用该管线指针，且若本条读管道已被释放则本次搬动结束、返回已搬字节。
6. **非阻塞来源三个**（socket 分支）：`SPLICE_F_NONBLOCK`、输入 socket fd 的 `O_NONBLOCK`（`unix_stream_splice_read` 自身判 `sock->file->f_flags`）、输出管道 fd 的 `O_NONBLOCK`（`do_splice` 对 pipe 出端把 `out->f_flags & O_NONBLOCK` 折进 `flags`）。既有 pipe/memfd/file 分支**不动**（仍只看 `SPLICE_F_NONBLOCK`）。
7. **源空/目标满/EOF/信号/EPIPE**（socket 分支）：源空且阻塞 → 挂起在输入方向管道的读等待（`lx_pipe_sleep(rpi, dir=0)`，重放续搬）；带非阻塞 → `-EAGAIN`；目标满且零字节搬动 → 阻塞挂 `out_pi` 写等待 / 非阻塞 `-EAGAIN`；已搬 `>0` 时目标满 → 短返回已搬量；EOF 判序先于非阻塞——对侧 `writers==0` 或对侧 `SHUT_WR` → 返回已搬量（0 即 EOF），本端 `SHUT_RD` → 0；目标管道无读者 → 先 `lx_sig_raise(13)` 置 SIGPIPE、返回 `-EPIPE`（已有搬动则先返回已搬量，与 T8 同）；零字节可搬且将有未屏蔽待投递信号 → `-EINTR`（不睡）。
8. **偏移判序（socket 入端）**：`off_in == NULL` 正常搬；`off_in != NULL` 先读 8 字节（失败 `-EFAULT`），值非 0 → `-ESPIPE`，值为 0 → 正常搬且不回写、不动任何 offset；`off_out != NULL` 且出端是管道仍按 T8 回 `-EINVAL`（既有边界，见 §1.1）。
9. **`len == 0` 返回 0**（不消费数据、不碰 SCM）；未知 flags（越出 `MOVE|NONBLOCK|MORE|GIFT`）仍 `-EINVAL`。
10. **单次搬运量上限**：仍受 `LX_PIPE_BUF=256`、`LX_IO_CHUNK` 限制；socketpair 每方向缓冲就是一条 `LX_PIPE_BUF` 管道，不存在额外扩容。
11. **T8 / T23 / T31 的其余边界不动**：tee 的 peek 不消费与方向校验、vmsplice 的 `LX_IOV_MAX`、`SPLICE_F_GIFT` 仅提示、真文件目标 `-EROFS`、跨进程 fd 传递不成立、无 `SO_PASSCRED`、单条报文 ≤256 B。

### 1.3 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_splice()` 26640（入端/出端 kind 白名单 ~26682、偏移检查 ~26700、主循环 ~26755、收尾短返回/EAGAIN/EOF/信号/挂起 ~26870）、`lx_tee()` 26929、`lx_vmsplice()` 27009；SCM 队列 `lx_scm_drop_front()` 4529、`lx_scm_flush_pipe()` 4545、`lx_scm_push()` 4571、`lx_scm_take()` 4592、`lx_scm_ref_inc/dec` ~4440/4490；socketpair 端点 `lx_sp_fd()` 4776、`lx_sp_rch()/lx_sp_wch()/lx_sp_epbit()` 4802/4806/4811、`lx_sp_read()` 4894（STREAM 分支的 EOF/非阻塞/信号/`lx_pipe_sleep` 样板）、`lx_sp_sendmsg()` 11254、`lx_sp_recvmsg()` 11310；数据结构 `lx_scm_t`/`lx_pipe_t` ~1570/1596；分发 `lx_vmsplice/splice/tee` 32934/32937/32940；`LX_SPLICE_F_*` ~26633。
- `kernelsrc/tests/test_linux_abi_host.c`：T8 旧 splice/tee/vmsplice 用例 19650–20115（本批**不改**其中任何断言）；`t_t31()` 26125、`t_t32()` 在其后（~26670），主函数 `t_t32(&c);` 之后接 `t_t33(&c);`；socketpair/SCM 夹具 `sock_run`/`net_reset`/`fresh`/`ck_pending`/`g_block_calls` 与 T31 的 `T31_*` 数据区（~26086 起）。
- 判据文档：`docs/Linux二进制100%兼容-口径与路线图.md` §3 读数、§3.2 的 `splice`/`tee`/`vmsplice` 行与 T23/T31 边界行、§4 追加 T33 里程碑行。

## 2. 判据（起批前冻结，逐条机械可判）

### 2.1 正向判据

1. **宿主用例全绿**：`test_linux_abi_host` 新档 `t_t33()` 内所有断言通过；T8 旧断言原样通过；各档 checks 数只增不减；SCM 相关子项按 socket 档守护，默认档至少覆盖 STREAM 搬运/偏移/类型钉住/EAGAIN/EOF/EPIPE 与带记录停边界（无需 SCM 夹具的部分）。
2. **基本搬运**：`socketpair(AF_UNIX, SOCK_STREAM)` 对端 `send` 5 字节，`splice(p[0], NULL, pipe_w, NULL, 5, 0)` → 返回 5；从管道读端读出同样的 5 字节；再 `recvfrom(p[0], ..., MSG_DONTWAIT)` → `-EAGAIN`（数据确实被消费走）。
3. **短读与字节流**：`len=3` 只搬 3 字节，剩余 2 字节仍可被下一次 `splice`/`recv` 读到；无 SCM 时两次 `send`（各 4 B）后一次 `splice(len=8)` → 8（STREAM 无报文边界，不按 send 段截断）。
4. **非阻塞三来源**：空 socket + `SPLICE_F_NONBLOCK` → `-EAGAIN`；空 socket + fd `O_NONBLOCK`（无 flag）→ `-EAGAIN`；空 socket + 阻塞 socket + 出端管道 fd `O_NONBLOCK` → `-EAGAIN`。
5. **阻塞与重放**：空 socket、阻塞、无信号 → `splice` 登记管道等待重放（`g_block_calls` +1、`ck_pending` 真），不伪造返回值；重放后数据已到则搬完返回字节数。
6. **EOF 与 shutdown**：对端 `close` 且本端已搬完缓冲 → 0；对端 `shutdown(SHUT_WR)` 且数据搬完后 → 0；本端 `shutdown(SHUT_RD)` → 0。
7. **目标管道状态**：目标管道满（零搬动）+ 非阻塞 → `-EAGAIN`；目标满 + 阻塞 → 挂起重放；目标只剩 `k` 字节空位 → 短返回 `k`；目标无读者 → `-EPIPE` 且 `ck_pending` 能看出 SIGPIPE 已置位（`sigpending` 有 SIGPIPE）。
8. **信号打断**：空 socket、阻塞、`SIGUSR1` 已 pending → `-EINTR` 且没睡（`g_block_calls == 0`）。
9. **偏移判序**：`off_in` 指向 `loff_t 0` → 正常搬到数据并返回字节数；`off_in` 指向非 0（如 7）→ `-ESPIPE` 且数据未被消费；`off_in` 坏指针（窗口外）→ `-EFAULT`。
10. **`len==0` / 未知 flags**：`len=0` → 0 且数据留在 socket；未知 flags（如 0x1000）→ `-EINVAL`。
11. **SCM 消费边界（socket 档）**：
    a. **引用释放**：发方建管道 `(pr, pw)`，`sendmsg(p[0], 4 B + SCM_RIGHTS(pr))` 后 `close(pr)` 本地引用；收方 `splice(p[1] → pipe, len=4)` → 4，管道里拿到 4 B；此刻被钉的 `pr` 引用应已释放 → 对 `pw` 写应得 `-EPIPE`（并置 SIGPIPE）；收方 fd 表没有新增 fd（一个 fd 计数快照前后相同）；收方 fd 上后续 `recvfrom(DONTWAIT)` → `-EAGAIN`。
    b. **带 fd 报文尾停**：`sendmsg(4 B + fd)` 后紧跟 `send(4 B)`；`splice(len=8)` → 返回 4（在带 fd 报文尾停），`splice(len=8)` 再返回 4。
    c. **部分消费 + 记录对齐**：`sendmsg(8 B + fd)`；`splice(len=3)` → 3（fd 引用当场释放、记录 `remain=5`/`delivered=1`）；再 `sendmsg(4 B + fd2)`；收方 `recvmsg(5 B)` → 返回 5、无 cmsg、无 `MSG_CTRUNC`；再 `recvmsg(16 B + 控制缓冲)` → 返回 4 且拿到第二个 fd（fd 可用，读出与发送方一致的字节）。
    d. **普通前缀 + 带 fd 报文**：`send(4 B plain)` + `sendmsg(4 B + fd)`；`splice(len=8)` → 8（先跨普通字节，到带 fd 报文尾停），fd 引用已释放（观察同 a）。
    e. **记录不脏**：a–d 任一步后，再发一条正常带 fd 消息并用 `recvmsg` 收，仍按 T31 语义交付（队列头尾没串）。
12. **类型与方向钉住**：`splice(dgram_pair[0] → pipe)` → `-EINVAL`；`splice(seqpacket_pair[0] → pipe)` → `-EINVAL`；`splice(pipe_r → socketpair_st)` → `-EINVAL`；`tee(socketpair_st → pipe)` → `-EINVAL`；`tee(pipe → socketpair_st)` → `-EINVAL`；`vmsplice(socketpair_st, ...)` → `-EBADF`。
13. **覆盖率**：`coverage_gate.py` 的 `arkrtos_linux_abi` 并集 **≥ 97.60（基线只许上提，禁止 `--update`）**。
14. **子门禁**：`linux_abi_gate` 14 passed；`warn_gate` 零告警；全量 `ci_gate --jobs 1` **143 passed / 0 failed / 0 skipped**（`api-doc` 若 WIP 未落仍红须如实列出读数，不掩盖）；`icount-stack` 判据行读数不劣化、`-icount` 档零 FATAL。

### 2.2 反假绿（坏样本必须被判红）

1. 把 socket 分支当普通管道路径只搬字节、不碰 SCM 队列：判据 11a（`pw` 不会 `-EPIPE`、引用泄漏）与 11c（fd 错挂/重复交付）红。
2. 挪走记录但不还 `lx_scm_ref_dec`：11a 的写端 `-EPIPE` 观察不到，红。
3. 带 fd 报文后继续搬到满 `len` 不停：11b / 11d 返回 8 而不是 4，红。
4. 对 DGRAM / SEQPACKET 或 pipe→socket 放行：判据 12 红。
5. 只看 `SPLICE_F_NONBLOCK`，不看 socket fd / 出端管道 fd 的 `O_NONBLOCK`：判据 4 红。
6. `off_in` 非零仍当旧白名单回 `-EINVAL`，或忽略 `off_in` 照常搬：判据 9 红。
7. 改完 `coverage_gate` 掉到 97.60 以下：必须红（不许 `--update`）。

## 3. 实现要点（判序照内核，边界照 §1.2）

- **入端放宽**：`lx_splice` 的入端白名单加 `LX_FD_SOCKPAIR`，但仅当 `s_stype == LX_SOCK_STREAM`；DGRAM/SEQPACKET 仍在第一道判 `-EINVAL`。出端白名单不变（`PIPE_W`/`MEMFD`/`FILE`），所以 socket 当出端自然 `-EINVAL`。至少一端是管道的首条判定保持：socket 入端 + 管道出端通过。
- **偏移**：socket 入端先处理 `uin_off`：非 0 复制 8 字节（失败 `-EFAULT`），值非 0 → `-ESPIPE`，值为 0 继续（不进入后面的 `off_in`/`s_fd[].off` 处理）。
- **socket→pipe 搬运**（新函数 `lx_splice_sp_to_pipe(p_ctx, in_idx, out_idx, len, flags)`，在 `lx_splice` 里分支调用）：取 `sp/ep/rpi/out_pi`、`epbit/peerbit`；本端 `shut_rd` → 0；`len==0` → 0；`out_pi.readers==0` → 置 SIGPIPE 回 `-EPIPE`；非阻塞 `nb = (SPLICE_F_NONBLOCK) || (s_fd[in_idx].fl & LX_O_NONBLOCK) || (s_fd[out_idx].fl & LX_O_NONBLOCK)`。
- **循环**：每次 `want = min(len-done, LX_IO_CHUNK)`；`space = LX_PIPE_BUF - out.count`；`avail = s_pipe[rpi].count`；`n = min(want, space, avail)`；若队首 SCM 记录有效且 `remain>0`，`n = min(n, remain)`（报文边界）。复制 `n` 字节（`rpi.tail → out.head`，各自环回）；更新两边头尾计数；`done += n`。然后调 SCM 记账助手 `lx_scm_splice_consume(rpi, n, &stop)`：
  - 按 `n` 逐条推进队首记录：未交付且 `nfd>0` 的快照拷进局部数组、置 `delivered=1`/`nfd=0`；`remain -= take`；`remain==0` 则 `lx_scm_drop_front`；记录下 `had_fds`。`k` 扣完或队首空了为止。
  - 记账与 `lx_scm_drop_front` 全部做完后，再把局部快照逐个 `lx_scm_ref_dec`（避免还引用触发 `lx_scm_flush_pipe` 改到队列中途）；若 `s_pipe[rpi].used==0`，结束循环。
  - 任一被碰到且有 fds 的记录置 `stop=1`（镜像 `if (scm.fp) break`）。
  - 每次搬动后 `lx_pipe_wake(rpi,1)`、`lx_pipe_wake(out_pi,0)`；`stop` 或 `done>=len` 或下一轮 `n==0` 时跳出。
- **收尾**：`done>0` → 返回 `done`（已短写不再等）；`done==0`：本端 `SHUT_RD` → 0；对侧 `writers==0` 或对侧 `SHUT_WR` → 0；非阻塞 → `-EAGAIN`；待投递信号 → `-EINTR`；否则若 `space==0` → `lx_pipe_sleep(p_ctx, me, out_pi, 1u, 0u)`，否则 `lx_pipe_sleep(p_ctx, me, rpi, 0u, 0u)`；所有返回路径 `lx_pipe_forget(me)`。
- **助手函数**：`lx_scm_splice_consume(int32 pi, uint32 n, uint8 *p_stop)` 放在 `lx_scm_drop_front()` 附近（它与 `lx_scm_drop_front`/`lx_scm_ref_dec` 一样不依赖 socket 档宏，管道结构里的 `scm_*` 字段始终存在）；`#if` 需要的 socket 宏写法照该文件现有风格。
- **C 语言口径**：内核无 `uint64` typedef，用 `unsigned long long`/`long long`；`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 是 CRLF-pure，改文件必须二进制读写并校验 `b.count(b'\n')==b.count(b'\r\n')`。
- **测试数据区**：`t_t33()` 的偏移避开 `T31_*`（0x20000 段）与既有 `T_*_OFF`；socketpair 夹具复用 T23/T31 现有 `sock_run`/`net_reset`/`fresh`/`ck_pending`/`g_block_calls` 写法；SCM 子项放在 `#if (ARKRTOS_USE_LINUX_SOCKET == 1)` 守护内（与 `t_t31` 一致）。

## 4. 交付物与门禁

| 交付物 | 内容 |
|--------|------|
| 内核 | `kernelsrc/src/arkrtos_linux_abi.c`：`lx_splice` 入端放宽（仅 STREAM socketpair）、socket 入端偏移判序（`-ESPIPE`/`-EFAULT`）、`lx_splice_sp_to_pipe()`、`lx_scm_splice_consume()` 与 SCM 丢弃/停边界 |
| 用例 | `kernelsrc/tests/test_linux_abi_host.c`：`t_t33()`（§2.1 第 2–12 条逐条断言），T8 旧断言不改 |
| 文档 | 本文；`口径与路线图.md` §3/§3.2/§4；`docs/README.md` 与 `docs/README.en.md` 索引 |
| 门禁 | 宿主各档（含 FORCE64/FORCE32/socket 档）+ `linux_abi_gate` + `coverage_gate`（禁 `--update`）+ `warn_gate` + 全量 `ci_gate --jobs 1` + `icount-stack` |

## 5. 本批不做（保持表态，理由在 §1.1）

DGRAM/SEQPACKET 的 splice（Linux 本身 `-EINVAL`）、pipe→socket 的 splice（无 `.splice_write`，`-EINVAL`）、`tee`/`vmsplice` 对 socketpair（`-EINVAL`/`-EBADF`）、命名 socket、`SO_PASSCRED`/`SO_PASSPIDFD` 自动补凭证、AF_INET 的 control 消息、`io_uring` 的 pipe/socket 读写、表态表 25 条（T30 已核）、T8 既有管道端偏移 `-EINVAL` 口径、epoll ET 细化、跨进程 fd 传递。
