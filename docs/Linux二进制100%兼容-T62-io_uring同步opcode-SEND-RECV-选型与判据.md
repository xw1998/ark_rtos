# T62：io_uring 同步 opcode 扩展：SEND / RECV（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T61 后本层 io_uring 已有 33 个同步 opcode 真实现（SOCKET 档；非 SOCKET 档 31 个），但 `SEND(26)`/`RECV(27)` 仍落 `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t62_probe.c`～`t62_probe4.c`
实测补齐 `SEND(26)`/`RECV(27)` 的受限真实现：复用本层 syscall 收发语义（socketpair 的 `lx_sp_read`/`lx_sp_write` 与 net 服务的
`ARKRTOS_NET_SUB_SEND`/`_RECV`），叠加 io_uring 外壳规则（字段映射、RECV prep 校验、固定槽、net pending 重放）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`MSG_DONTWAIT` 防阻塞）：

| 用例 | WSL 6.18 实测 | 本层现状（T61） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`SEND=26`、`RECV=27` | probe `flags=0x1`（SUPPORTED），两者均可提交 | `res=-EINVAL` | **做成真实现（仅 SOCKET 档）** |
| `SEND` 字段：`fd@4`=fd、`addr@16`=buf、`len@24`=len、`rw_flags@28`=msg_flags | 成功收发；`off=0`/`off=-1` 都成功（忽略 `off`）；`ioprio@2`/`buf_index@40`/`file_index@44`/`addr3@48` 忽略 | `-EINVAL` | **同字段；`off` 忽略** |
| `RECV` 字段：同上 | 字段同上；**prep 校验 `off@8 != 0` 或 `file_index@44 != 0` → `-EINVAL`(22)**（`off=1`+坏 fd、`file_index=1`+坏 fd 都 `-EINVAL`，先于 fd）；`ioprio`/`buf_index`/`addr3` 忽略 | `-EINVAL` | **同判序：prep 先于一切** |
| `SEND` `IOSQE_FIXED_FILE` / `IOSQE_ASYNC` | FIXED 全局按固定槽解析：无表 → `-EBADF`(9)，有表正常收发；ASYNC 接受 | 本层 SQE flags 全局只认 FIXED 位 | **FIXED 走固定槽；其余 SQE flags 保持全局口径** |
| 判序：fd → 种类 → len → 数据 | 坏 fd → `-EBADF`；pipe/console（含 `addr=0 len=5`）→ `-ENOTSOCK`(88)；`len==0`（`addr=0 len=0` 也）回 0；socketpair `addr=0 len=5` → `-EFAULT`(14)（SEND） | 本层 syscall 发送同判序 | **同：pick_file → 种类 → len==0 → 拷/读** |
| `RECV` `addr=0` 与空队列 | 空 socketpair `addr=0 len=5 MSG_DONTWAIT` → `-EAGAIN`(11)（addr 不预判）、有数据才 `-EFAULT` | — | **同：先读/判空，再拷用户缓冲** |
| `RECV` 空队列 / 非阻塞 | `MSG_DONTWAIT` → `-EAGAIN`；socket 带 O_NONBLOCK 同；阻塞不测（会挂） | — | **非阻塞/DONTWAIT → `-EAGAIN`；阻塞 → `LX_RET_RETRY` 由 SVC 重放** |
| 标志与报文语义 | `MSG_NOSIGNAL`/`MSG_OOB`/`MSG_PEEK`/未知高位（0x40000000）都接受；`MSG_PEEK` 不消费；`MSG_TRUNC` STREAM 回实际拷贝、DGRAM 回整条长；DGRAM socketpair 正常 | `lx_sp_read`/`write` 已支持 PEEK/TRUNC/DONTWAIT/NOSIGNAL | **同：复用 socketpair 标志语义；OOB/WAITALL 等不实现语义（边界 4）** |
| 对端关闭 | 空队列 `MSG_DONTWAIT` → 0（EOF）；写 `MSG_NOSIGNAL` → `-EPIPE`(32)；已关 fd → `-EBADF` | `lx_sp_read`/`write` 同 | **同，无改动** |
| 固定槽 + socketpair | `REGISTER_FILES` 注册 socketpair 后 `IOSQE_FIXED_FILE` 收发均成功；无表 FIXED → `-EBADF` | T52/T61 固定槽为 `lx_fd_t` 快照 | **支持：`lx_sp_read_f`/`lx_sp_write_f` 接 `const lx_fd_t *`，SCM 记录/消费同步** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `SEND(26)`/`RECV(27)` 两个同步 opcode，且只在 `ARKRTOS_USE_LINUX_SOCKET == 1` 档编译：
   SOCKET 档（socket/64/combo/sigio_socket/sigio_64）`lx_uring_op_supported` 多标 26、27（由 33 位变 35 位）；
   default/fork/sigio 三档 op26/27 仍为 0（SQE 落 `res=-EINVAL`）。
2. 接收对象只有两类：本地 socketpair（`LX_FD_SOCKPAIR`）与 net socket（`LX_FD_SOCKET`），其余 fd 种类一律 `-ENOTSOCK`。
   net 路径沿用 syscall `sendto`/`recvfrom` 的受限口径：`len > 0xFFFF` → `-EMSGSIZE`；只认 `MSG_DONTWAIT`/`O_NONBLOCK` 判 `-EAGAIN`，
   不向 net 服务转发 lwIP 之外的 flags；无任务身份 `lx_sock_me_ok() < 0` → `-ENOSYS`；SEND 不支持带地址（connected socket 语义）。
3. `fd <= 2` 且无 dup 别名（不在本层进程 fd 表里）时，`lx_uring_pick_file` 走 `lx_fd_find` 返回 0 → `-EBADF`；
   WSL 上 stdin 是字符设备/管道，回 `-ENOTSOCK`。这是本层既有 fd 表建模差异，本批如实登记不扩大改动。
   注册在 fd 表里的 console/pipe 等种类按判序回 `-ENOTSOCK`。
4. socketpair 标志语义原样复用 `lx_sp_read`/`lx_sp_write`：认 `MSG_PEEK`/`MSG_TRUNC`/`MSG_DONTWAIT`/`MSG_NOSIGNAL`；
   `MSG_OOB`（WSL 在 AF_UNIX 回 1 字节）、`MSG_WAITALL`（短读）、未知高位标志本层只“接受不拒”，不实现额外语义。
5. 固定槽支持：为确保固定槽快照（`lx_fd_t` 拷贝）可收发，把 `lx_sp_read`/`lx_sp_write` 拆出接受 `const lx_fd_t *` 的内部实现
   （`lx_sp_read_f`/`lx_sp_write_f`），原函数保留为按 `s_fd[idx]` 的薄封装；固定槽收发成功后同样调用
   `lx_sp_scm_record`/`lx_sp_scm_discard`（`whole = stype != STREAM`），保持 SCM 记录与消费同步。
6. 同步内联：非阻塞/DONTWAIT 或立即有结果时直接返回；socketpair 或 net 会阻塞时返回 `LX_RET_RETRY`（exec 内不真睡眠），
   `lx_uring_enter` 不写 CQE、不推进该 SQE 的 `sq_head`（前 i 个已完成项照常写回并推进 `sq_head+i`），整个 enter 返回
   `LX_RET_RETRY` 由 SVC 重放；无重放端口（宿主 `g_restart_rc=-1`）如实回 `-EAGAIN` 进 CQE。
7. `RECV` prep 严格：`off@8 != 0 || file_index@44 != 0` 一律 `-EINVAL`（即使带 `IOSQE_FIXED_FILE`，槽号在 `fd@4`，
   `file_index` 仍须为 0）；`SEND` 忽略 `off` 与 `file_index`；两者 `ioprio`/`buf_index`/`addr3` 忽略（WSL 实测一致）。
8. SQE flags 沿本层全局口径：只认 `IOSQE_FIXED_FILE(0x1)`，其余位一律 `-EINVAL`；`IOSQE_ASYNC` 在 WSL 被接受，本层实际不建异步等待（边界）。
9. socketpair 缓冲沿用 `LX_PIPE_BUF == 256`：大块 SEND 在非阻塞下可能部分写（`res < len`，与管道语义一致），
   不冒充 Linux AF_UNIX 流的大缓冲与完整语义。
10. 失败路径不消耗进程 fd 槽、不额外发 net 请求：prep/种类/len 失败先于数据路径；net 失败/重放不会留下半写 CQE。
11. 不改系统调用号表、不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量 `ci_gate`/`coverage_gate`
    （留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。
12. 旧 `T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` 段 probe keep 集在本批订正为 35 位（SOCKET 档加 26、27）；
    `T61 G` 段 33 位循环断言同步改为 35 位并断言 op26/op27。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t62` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. SEND socketpair 成功面：AF_UNIX STREAM socketpair，`SEND(fd=sp[0], addr=buf, len=5, rw_flags=0)` → `res==5`、`user_data` 回显；
   对端用本层 syscall `recv`（或 `t_socketpair` 入口）读出 5 字节内容一致；`off=0` 与 `off=-1` 都成功且各送 5 字节；`ioprio`/`buf_index`/`addr3`/`file_index` 非 0 忽略成功。
2. RECV socketpair 成功面与报文语义：STREAM 有数据时 `RECV(fd=sp[1], addr=rbuf, len=5, flags=MSG_DONTWAIT)` → `res==5` 且 `rbuf` 内容一致；
   `MSG_PEEK` 连续两次都回 5 且不消费，随后普通 RECV 仍回 5；DGRAM socketpair SEND 5 字节后 `RECV(len=2, MSG_TRUNC|MSG_DONTWAIT)` → `res==5`（整条长），
   再 `RECV(len=5, MSG_DONTWAIT)` 读出数据，再读 → `-EAGAIN`。
3. `len == 0` 与判序：SEND `addr=0 len=0` → `res==0`；RECV 空队列 `addr=0 len=0 MSG_DONTWAIT` → `res==0`（不因空队列回 EAGAIN）；
   pipe fd（已注册在 fd 表）`len=0` 与 `len=5 addr=0` 都 → `-ENOTSOCK`（种类先于 len 与 addr）；console 同 `-ENOTSOCK`。
4. RECV prep 闸门：`off=1` + 坏 fd → `-EINVAL`；`file_index=1` + 坏 fd → `-EINVAL`；`file_index=1` + 正常 socketpair（带/不带 FIXED 位）→ `-EINVAL`；
   SEND `off=1`/`off=-1`、`file_index=1`（非 FIXED）均被忽略成功（`file_index` 仅在 FIXED 语义下无意义）。
5. 错误码面：坏 fd（未打开/已关）→ `-EBADF`；pipe/console → `-ENOTSOCK`；对端关闭空队列 RECV DONTWAIT → `res==0`（EOF）；
   对端关闭 SEND 带 `MSG_NOSIGNAL` → `-EPIPE`；未知非法 fd 失败后不消耗 fd 槽。
6. EFAULT 与 EAGAIN：SEND socketpair `addr=0 len=5` → `-EFAULT`；RECV 空 socketpair `addr=0 len=5 MSG_DONTWAIT` → `-EAGAIN`（addr 不预判）；
   RECV 有数据但 `addr=0 len=5` → `-EFAULT`。
7. 非阻塞判定与标志容忍：SOCK_NONBLOCK 的 socketpair 不带 DONTWAIT 空读 → `-EAGAIN`；带 `MSG_DONTWAIT` 的阻塞 socketpair 空读 → `-EAGAIN`；
   未知高位 flag（0x40000000）与 `MSG_NOSIGNAL`/`MSG_OOB`/`MSG_WAITALL` 不被拒（有数据时正常返回）。
8. 固定槽收发与 SCM 同步：`REGISTER_FILES nr=2`（socketpair 两端）后 `IOSQE_FIXED_FILE` SEND 槽 0 → `res==5`、固定槽 RECV 槽 1 DONTWAIT → `res==5` 内容一致；
   无表 FIXED → `-EBADF`；槽号越界 → `-EBADF`；固定槽 SCM：接收端开 `SO_PASSCRED` 后经 FIXED SEND，接收端 `recvmsg` 收到凭证控制消息；
   经 io_uring RECV 消费后 SCM 记录同步丢弃（不重复交付）。
9. net socket 收发与重放：经 T61 `SOCKET(45)`（或 syscall socket）建 AF_INET STREAM 并配 net mock；SEND → `g_net_opn[SUB_SEND]` 增 1、
   `g_net_arg` 含安装时的 net handle/用户 buf/len，`res` 回显 mock 结果；RECV → `SUB_RECV` 增 1；`len > 0xFFFF` → `-EMSGSIZE` 且不发 net 请求；
   `len==0` → `0` 且不发 net 请求；net 回 EAGAIN + DONTWAIT/非阻塞 → `-EAGAIN`；`g_net_pending=1`/`g_restart_rc=0` 时第一次 enter 不写 CQE、
   不推进当前 SQE，重放后 CQE 得结果且 net 请求总数恰为 2；`g_restart_rc=-1` 时如实 `-EAGAIN` 进 CQE；固定槽里的 net socket 收发同样走 net 路径。
10. probe 与档位：SOCKET 档 `REGISTER_PROBE` op26=1、op27=1（同时 op45=1），共 35 位；default/fork/sigio 档 op26=op27=0；
    `T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` keep 集 35 位并断言 op26/op27；`T61 G` 循环断言 35 位；
    八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；`linux_abi_gate` 14 passed / 0 failed；
    `warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
11. 不得假发送：SEND 返回 5 后对端必须真的读到 5 字节 `AAAAA`，且接收方消费后队列空（再读 `-EAGAIN`）；不得只回长度不写数据。
12. 不得假接收：RECV 返回 5 后必须真的写入用户缓冲，且 `MSG_PEEK` 不消费（连续两次同内容，普通 RECV 后队列空）；不得直接清零缓冲凑数。
13. 不得忽略 RECV prep：`off!=0` 或 `file_index!=0` 对坏 fd 也必须先 `-EINVAL`；SEND 不得被 `off/file_index` 误拒。
14. 不得颠倒判序：pipe/console 即使 `len=0`/`addr=0` 也必须 `-ENOTSOCK`；坏 fd 必须 `-EBADF`；空队列 RECV `addr=0` 必须 `-EAGAIN` 而非 `-EFAULT`。
15. 不得漏拷或漏判：有数据 RECV `addr=0` 必须 `-EFAULT`；SEND `addr=0 len=5` 必须 `-EFAULT`；不得把空指针当 0 返回。
16. 不得丢失 retry 语义：net pending 时 `LX_RET_RETRY` 不能被当 CQE.res 写出、不能写 CQE；重放后 net 请求总数恰为 2，结果与 user_data 不丢。
17. 不得固定槽退化：无表 FIXED 必须 `-EBADF`，槽号越界必须 `-EBADF`；FIXED SEND/RECV 必须操作注册时那对 socketpair（内容串通、SCM 同步），不得偷用 fd 0 或当前表。
18. 不得向 net 转发 flags / 越界长度：`len > 0xFFFF` 必须在提交前 `-EMSGSIZE` 且 `g_net_calls` 不增；`len==0` 不发请求。
19. 不得在非 SOCKET 档露出 op26/27 或引入编译告警：default 档 probe op26=op27=0；`warn_gate` OK；不改号表、不碰 17 个 WIP 文件。
20. 不得改红既有断言：`t_socket`、`t_socketpair`、`t_sendmsg`、`t_t61` 既有断言 0 failed；既有 probe keep 集 35 位订正不得破坏其余位断言。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_SEND(26)`/`LX_URING_OP_RECV(27)` 常量；抽 `lx_sp_read_f`/`lx_sp_write_f`
  （接 `const lx_fd_t *`，原 `lx_sp_read`/`lx_sp_write` 变薄封装）；`lx_uring_op_supported`（SOCKET 档加 op26/27，33→35 位）；
  `lx_uring_exec` 的 `SEND(26)`/`RECV(27)` case（RECV prep 校验、pick_file、种类判定、len==0、socketpair 收发+SCM 同步、net submit+EAGAIN/retry）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t62` 用例、main 接线、五处 probe keep 集订正为 35 位并断言 op26/op27、`T61 G` 循环位更新。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
