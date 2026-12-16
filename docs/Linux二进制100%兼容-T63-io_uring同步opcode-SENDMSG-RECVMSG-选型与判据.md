# T63：io_uring 同步 opcode 扩展：SENDMSG / RECVMSG（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

订正注（2026-12-16，实现前）：初版冻结稿误把本批 opcode 写成 28/41；按 Linux uapi 与 WSL 6.18 头文件，
28=OPENAT2、41=FSETXATTR（本层 T34/T56 已实现，值与 WSL 一致），SENDMSG=9、RECVMSG=10（探针实际用的是
`IORING_OP_SENDMSG`/`IORING_OP_RECVMSG` 宏，即 9/10，§1 实测读数均对应 9/10）。本注仅订正号值，选型、边界与判据不变。

## 0. 一句话

T62 后本层 io_uring 已有 35 个同步 opcode 真实现（SOCKET 档 35 位，非 SOCKET 档 31 位），但 `SENDMSG(9)`/`RECVMSG(10)` 仍落 `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t63_probe.c`～`t63_probe3.c`
实测补齐 `SENDMSG(9)`/`RECVMSG(10)` 的受限真实现：复用本层 syscall `lx_sendmsg_core`/`lx_recvmsg_core` 的语义
（socketpair 的 iovec/控制消息/凭证/来源地址，net 的 `SUB_SEND`/`SUB_RECV`/`SUB_SENDTO`/`SUB_RECVFROM`），
叠加 io_uring 外壳规则（字段映射、off/len/splice_fd_in 判序、固定槽、net pending 重放）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`MSG_DONTWAIT` 防阻塞）：

| 用例 | WSL 6.18 实测 | 本层现状（T62） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`SENDMSG=9`、`RECVMSG=10` | uapi `IORING_OP_SENDMSG=9`、`IORING_OP_RECVMSG=10`（WSL 6.18 头文件实测），probe `op9.flags=0x1`、`op10.flags=0x1`，两者均可提交 | `res=-EINVAL` | **做成真实现（仅 SOCKET 档）** |
| `SENDMSG`/`RECVMSG` 字段：`fd@4`=fd、`addr@16`=msghdr*、`len@24`、`rw_flags@28`=msg_flags | `len` 取 0/1/28/56/64/4096/0x7fffffff 均成功（不参与数据长度）；`len>=0x80000000` → `-EINVAL`(22)；`off@8 != 0` → `-EINVAL`（`off=1`/`off=-1`/`off=MSG_DONTWAIT` 全 `-EINVAL`） | `-EINVAL` | **同字段：`len` 只做高半位校验后忽略；`off` 必须 0** |
| prep 字段：`ioprio@2`/`buf_index@40`/`addr3@48`/`splice_fd_in@44` | 有效 fd 时 `ioprio=1`/`buf_index=1`/`addr3=1` 接受；`splice_fd_in@44=1` → `-EINVAL`；`badfd + splice_fd_in=1` → `-EBADF`（fd 先于 splice 校验） | — | **同：ioprio/buf_index/addr3 忽略；偏移 44 非 0 在 fd 之后判 `-EINVAL`** |
| 判序：prep → msghdr 拷贝 → fd → splice → 种类 | `badfd + off=1 + addr=0` → `-EINVAL`（prep 最先）；`badfd + len=0x80000000` → `-EINVAL`；`badfd + addr=0` → `-EFAULT`(14)（msghdr 拷贝先于 fd）；pipe + `addr=0` → `-EFAULT`；`badfd` 有效 msg → `-EBADF`(9)；pipe 有效 msg → `-ENOTSOCK`(88) | `-EINVAL` | **同判序：prep(off/len) → msghdr 拷贝(-EFAULT) → pick_file(-EBADF) → splice(-EINVAL) → 种类(-ENOTSOCK) → 核心** |
| msghdr/iov 错误面 | `addr=0` → `-EFAULT`；`iov=0 iovlen=1` → `-EFAULT`；`iov base=0 len=5` → `-EFAULT`；`iovlen=0 total=0` → 0；control 坏指针（1B）→ `-EFAULT`；`iovlen=17` WSL 接受（UIO_MAXIOV=1024） | 本层 syscall `lx_msg_read`/`lx_msg_sum`/`lx_msg_gather` 同源；`LX_MSG_IOV_MAX=16` 超限 `-EINVAL` | **复用核心：错误面同 syscall；iov 段数上限 16 沿用（边界 4）** |
| socketpair 收发 + 控制消息 | `SENDMSG` 5 字节 → 对端 `RECVMSG` 读出；`SO_PASSCRED` 接收端 `RECVMSG` 收到 32 字节凭证 cmsg；`sm.msg_flags` 回写 0 | `lx_sp_sendmsg`/`lx_sp_recvmsg` 已支持 iovec/SCM_RIGHTS/SCM_CREDENTIALS/PEEK/DONTWAIT/NOSIGNAL | **同：复用 `lx_sp_sendmsg`/`lx_sp_recvmsg`** |
| `msg_name` 语义 | `SENDMSG` 带非空 `msg_name`（AF_UNIX socketpair）→ `-EISCONN`(106)；`RECVMSG` 带 `msg_name` 匿名对 → 返回 5 字节且 `namelen=0`、缓冲不改 | `lx_sp_sendmsg` 非空 name → `-EISCONN`；`lx_sp_recvmsg` 写 `sockaddr_un{AF_UNIX}` 且 `namelen=2` | **发送同；接收沿用 T31 口径（写 family+len=2），与 WSL 6.18 io_uring 实测的 `namelen=0` 差异如实登记（边界 6）** |
| 非阻塞 / 空队列 / 对端关闭 | `MSG_DONTWAIT` 空 socketpair → `-EAGAIN`(11)；对端关闭 `RECVMSG` → 0（EOF）；`SENDMSG` 对端关闭 → `-EPIPE`(32) | T62 同 | **同：DONTWAIT/NONBLOCK → `-EAGAIN`；阻塞 `LX_RET_RETRY` 由 SVC 重放；无重放端口如实 `-EAGAIN`** |
| DGRAM 报文语义 | DGRAM `SENDMSG` 5 字节，`RECVMSG(len=2, MSG_TRUNC|DONTWAIT)` → `res=5`、`msg_flags=0x20`（MSG_TRUNC），随后 DONTWAIT 读空 → `-EAGAIN` | `lx_sp_recvmsg` 对 DGRAM `MSG_TRUNC` 回整条长 5；`msg_flags` 只回 `MSG_CTRUNC`（不置 MSG_TRUNC） | **同长与消费；`msg_flags` 写回沿用 T31（只含 MSG_CTRUNC），边界 5** |
| `IOSQE_FIXED_FILE` | `REGISTER_FILES` 后 FIXED 槽 0 `SENDMSG`/槽 1 `RECVMSG` 成功；槽越界 `-EBADF`；无表 FIXED `-EBADF`；FIXED+ASYNC 接受 | T52/T62 固定槽为 `lx_fd_t` 快照 | **支持：核心改接 `const lx_fd_t *`（`lx_sp_sendmsg_f`/`lx_sp_recvmsg_f`），原 syscall 薄封装；SCM 同步** |
| 编译告警/档位 | — | 仅 SOCKET 档有 socket 对象 | **仅 SOCKET 档编入；SOCKET 档 probe 加 9/10（35→37 位）** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `SENDMSG(9)`/`RECVMSG(10)` 两个同步 opcode，且只在 `ARKRTOS_USE_LINUX_SOCKET == 1` 档编译：
   SOCKET 档（socket/64/combo/sigio_socket/sigio_64）`lx_uring_op_supported` 多标 9、10（由 35 位变 37 位）；
   default/fork/sigio 三档 op9/op10 仍为 0（SQE 落 `res=-EINVAL`）。
2. 接收对象只有两类：本地 socketpair（`LX_FD_SOCKPAIR`）与 net socket（`LX_FD_SOCKET`），其余 fd 种类一律 `-ENOTSOCK`。
   net 路径沿用 syscall `lx_sendmsg_core`/`lx_recvmsg_core` 的受限口径：control 非空且非 0 长度 → `-EOPNOTSUPP`；
   单条消息拼进 `LX_MSG_BUF_MAX=2048` 内核缓冲（超出部分截断，与既有 syscall 一致）；只认 `MSG_DONTWAIT`/`O_NONBLOCK` 判 `-EAGAIN`；
   无任务身份 `lx_sock_me_ok() < 0` → `-ENOSYS`；`msg_name` 走 `SUB_SENDTO`/`SUB_RECVFROM`（地址布局同 syscall）。
3. `fd <= 2` 且无 dup 别名（不在本层进程 fd 表里）时，`lx_uring_pick_file` 返回 0 → `-EBADF`；
   WSL 上 stdin 是字符设备/管道，回 `-ENOTSOCK`（本层既有 fd 表建模差异，沿用 T62 边界，不扩大改动）。
   注册在 fd 表里的 console/pipe 等种类按判序回 `-ENOTSOCK`。
4. iovec 段数上限沿用本层 `LX_MSG_IOV_MAX=16`（超过 `-EINVAL`），单条消息总长拼入 `LX_MSG_BUF_MAX=2048`；
   WSL 接受 `iovlen=17`（UIO_MAXIOV=1024）且缓冲更大，属既有 syscall 口径差异。
5. socketpair 控制消息与报文语义原样复用 `lx_sp_sendmsg`/`lx_sp_recvmsg`：`SCM_RIGHTS`/`SCM_CREDENTIALS` 真交付，
   `MSG_PEEK`/`MSG_DONTWAIT`/`MSG_NOSIGNAL`/`MSG_TRUNC`（DGRAM 回整条长）按 T31 生效；
   `msg_flags` 只回写 `MSG_CTRUNC`、不置 `MSG_TRUNC`；`MSG_OOB`/`MSG_WAITALL` 等只“接受不拒”，不实现额外语义；
   DGRAM/SEQPACKET 按报文边界，STREAM 按字节流。
6. `RECVMSG` 的 `msg_name` 在 AF_UNIX 匿名 socketpair 上沿用 T31 写 `sockaddr_un{family=AF_UNIX}`、`namelen=2`；
   WSL 6.18 io_uring 实测回 `namelen=0` 且不改缓冲，属已知差异。`SENDMSG` 带非空 `msg_name` 与 WSL 一致回 `-EISCONN`。
7. 判序对齐 WSL：prep（`off!=0` 或 `len>=0x80000000` → `-EINVAL`，先于 msghdr 拷贝）→ msghdr 拷贝（`-EFAULT`）→
   `pick_file`（`-EBADF`）→ 偏移 44（`splice_fd_in`）非 0 → `-EINVAL`（fd 之后）→ 种类（`-ENOTSOCK`）→ 核心。
   `ioprio`/`buf_index`/`addr3` 忽略；偏移 44 在 SQE 里与旧 `file_index` 同字段，本层统一按 `splice_fd_in` 校验。
8. 同步内联：socketpair 阻塞路径返回内部 `-LX_ENOSYS`（宿主无重放端口）经本层映射 `-EAGAIN`；
   net 路径 `LX_RET_RETRY` 由 `lx_uring_enter` 交 SVC 重放（不写 CQE、不推进该 SQE），无重放端口如实 `-EAGAIN` 进 CQE。
9. 固定槽支持：`lx_sp_sendmsg_f`/`lx_sp_recvmsg_f` 接 `const lx_fd_t *` 快照，原 `lx_sp_sendmsg`/`lx_sp_recvmsg` 变薄封装；
   `REGISTER_FILES` 注册的槽可收发且 SCM 记录/凭证交付同步；无表或槽号越界 `-EBADF`；通道不存在的快照 `-EBADF`。
10. SQE flags 沿本层全局口径：只认 `IOSQE_FIXED_FILE(0x1)`，其余位一律 `-EINVAL`；WSL 接受 `IOSQE_ASYNC`，本层不建异步等待（边界）。
11. 失败路径不消耗进程 fd 槽、不额外发 net 请求；`SENDMSG` 控制消息坏指针/坏 cmsg 失败不泄漏引用、不挂队；
    不改系统调用号表、不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量 `ci_gate`/`coverage_gate`
    （留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。
12. 旧 `T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` 段 probe keep 集在本批订正为 37 位（SOCKET 档加 9、10）；
    `T61 G` 段循环断言同步改为 37 位并断言 op9/op10。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t63` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. probe 与档位：SOCKET 档 `REGISTER_PROBE` op9=1、op10=1（同时 op26/op27/op45=1），共 37 位；
   default/fork/sigio 档 op9=op10=0；`T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` keep 集 37 位并断言 op9/op10；`T61 G` 循环断言 37 位。
2. SENDMSG/RECVMSG socketpair 成功面：`SENDMSG(fd=sp[0], msghdr 1 段 iov=5 字节, len=1)` → `res==5`、`user_data` 回显；
   对端 `RECVMSG(fd=sp[1], msghdr 1 段 iov=5, rw_flags=MSG_DONTWAIT)` → `res==5` 且缓冲内容为 `AAAAA`；`len=0`/`len=28`/`len=64` 同样成功（`len` 只校验高半位后忽略）。
3. prep 闸门：`off=1` + 坏 fd + `addr=0` → `-EINVAL`；`len=0x80000000` + 坏 fd → `-EINVAL`；
   `off=-1`、`off=MSG_DONTWAIT` → `-EINVAL`；有效 fd `splice_fd_in=1` → `-EINVAL`；坏 fd `splice_fd_in=1` → `-EBADF`（fd 先于 splice）；
   `ioprio=1`/`buf_index=1`/`addr3=1` 忽略成功。
4. 判序面：坏 fd + `addr=0` → `-EFAULT`；pipe fd + `addr=0` → `-EFAULT`；坏 fd + 有效 msghdr → `-EBADF`；
   pipe/console + 有效 msghdr → `-ENOTSOCK`；空队列 `RECVMSG` 带 `MSG_DONTWAIT` → `-EAGAIN`。
5. msghdr/iovec 面：两段 iov（3+2）SENDMSG 后对端读出 `HELLO`；两段 iov RECVMSG 正确摊开（3+2、返回 5）；
   `iov=0 iovlen=1` → `-EFAULT`；`iov base=0 len=5` → `-EFAULT`；`iovlen=0`/总长 0 → `res==0`；
   `controllen=0` 的 control 指针不报错；`iovlen=17` → `-EINVAL`（本层上限 16）；`addr=0` → `-EFAULT`。
6. SCM 与凭证：接收端 `SO_PASSCRED` 后经 io_uring `SENDMSG`/`RECVMSG` 收到凭证控制消息（`msg_controllen>0`、`cmsg_level=SOL_SOCKET`、`cmsg_type=SCM_CREDENTIALS`）；
   `CONTROL` 坏 cmsg 长度 → `-EINVAL`/`-EFAULT` 不挂队；`SCM_RIGHTS` 经 io_uring `SENDMSG` 传出的 fd 经 io_uring `RECVMSG` 收到新 fd 且可读（复用 T31 语义）；
   `msg_flags` 回写：正常收包为 0，控制消息被截断时含 `MSG_CTRUNC`。
7. 标志与阻塞：`SOCK_NONBLOCK` socketpair 空队列无 DONTWAIT `RECVMSG` → `-EAGAIN`；阻塞 socketpair 空队列带 `MSG_DONTWAIT` → `-EAGAIN`；
   `MSG_PEEK` 连续两次同内容不消费，普通 `RECVMSG` 消费后队列空；DGRAM `SENDMSG` 5 字节后 `RECVMSG(len=2, MSG_TRUNC|DONTWAIT)` → `res==5`，
   再 DONTWAIT 读空 → `-EAGAIN`；对端关闭空队列 `RECVMSG` → 0（EOF）；对端关闭 `SENDMSG` 带 `MSG_NOSIGNAL` → `-EPIPE`。
8. `msg_name`：`SENDMSG` 带非空 `msg_name`（socketpair）→ `-EISCONN`；`RECVMSG` 带 `msg_name` 收到数据后 `namelen==2`、`sun_family==AF_UNIX`（T31 口径）。
9. 固定槽：`REGISTER_FILES nr=2`（socketpair 两端）后 `IOSQE_FIXED_FILE` SENDMSG 槽 0 → `res==5`、固定槽 RECVMSG 槽 1 → `res==5` 内容一致；
   无表 FIXED → `-EBADF`；槽号越界 → `-EBADF`；带 `IOSQE_FIXED_FILE` 的普通 fd 槽号不偷用当前表；FIXED 槽收发后 SCM 凭证仍同步；
   未注册固定槽的 net socket 走 `-EBADF`。
10. net socket 与重放：经 T61 `SOCKET(45)`（或 syscall socket）建 AF_INET STREAM/DGRAM 并配 net mock；`SENDMSG`（无 name）→ `g_net_opn[SUB_SEND]` 增 1，
    带 `msg_name` → `SUB_SENDTO` 且地址参数正确；`RECVMSG` → `SUB_RECV`，带 `msg_name` → `SUB_RECVFROM`；control 非空（controllen>0）→ `-EOPNOTSUPP` 且不发 net 请求；
    net 回 EAGAIN + DONTWAIT/非阻塞 → `-EAGAIN`；`g_net_pending=1`/`g_restart_rc=0` 时第一次 enter 不写 CQE、不推进当前 SQE，
    重放后 CQE 得结果且 net 请求总数恰为 2；`g_restart_rc=-1` 时如实 `-EAGAIN` 进 CQE；固定槽里的 net socket 同样走 net 路径。
11. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；`linux_abi_gate` 14 passed / 0 failed；
    `warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
12. 不得假发送：`SENDMSG` 返回 5 后对端 `RECVMSG`/syscall 必须真的读到 5 字节 `AAAAA`，消费后队列空（再读 `-EAGAIN`）；不得只回长度不写数据。
13. 不得假接收：`RECVMSG` 返回 5 后用户 iovec 缓冲必须真的被写入且多段 iov 按段摊开；`MSG_PEEK` 不得消费；不得直接清零缓冲凑数。
14. 不得忽略 prep 或颠倒判序：`off=1`/`len>=0x80000000` 对坏 fd + `addr=0` 必须先 `-EINVAL`；坏 fd + `addr=0` 必须 `-EFAULT`；
    坏 fd + 有效 msg 必须 `-EBADF`；`splice_fd_in=1` 在坏 fd 下必须 `-EBADF`、有效 fd 下必须 `-EINVAL`；不得把 `off` 之流当忽略字段。
15. 不得漏拷/漏判：`addr=0`、`iov=0 iovlen=1`、`iov base=0 len=5` 必须 `-EFAULT`；`iovlen=17` 必须 `-EINVAL`；不得把空指针当 0 返回。
16. 不得丢失 retry 语义：net pending 时 `LX_RET_RETRY` 不能被当 CQE.res 写出、不能写 CQE；重放后 net 请求总数恰为 2，结果与 user_data 不丢。
17. 不得固定槽退化：无表 FIXED 必须 `-EBADF`，槽号越界必须 `-EBADF`；FIXED SENDMSG/RECVMSG 必须操作注册时那对 socketpair（内容串通、SCM 同步），不得偷用 fd 0 或当前表。
18. 不得向 net 转发控制消息：`controllen>0` 的 `SENDMSG` 必须 `-EOPNOTSUPP` 且 `g_net_calls` 不增；`total==0` 不发请求。
19. 不得在非 SOCKET 档露出 op9/10 或引入编译告警：default 档 probe op9=op10=0；`warn_gate` OK；不改号表、不碰 17 个 WIP 文件。
20. 不得改红既有断言：`t_socket`、`t_socketpair`、`t_sendmsg`、`t_recvmsg`、`t_t61`、`t_t62` 既有断言 0 failed；既有 probe keep 集 37 位订正不得破坏其余位断言。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_SENDMSG(9)`/`LX_URING_OP_RECVMSG(10)` 常量；抽
  `lx_sp_sendmsg_f`/`lx_sp_recvmsg_f`（接 `const lx_fd_t *`，原 `lx_sp_sendmsg`/`lx_sp_recvmsg` 变薄封装）与
  `lx_sendmsg_core_f`/`lx_recvmsg_core_f`（接 `const lx_fd_t *`，syscall 核心按原 fd 解析后调用）；
  `lx_uring_op_supported`（SOCKET 档加 op9/op10，35→37 位）；`lx_uring_exec` 的 `SENDMSG(9)`/`RECVMSG(10)` case
  （prep off/len → msghdr 拷贝 → pick_file → splice 非 0 → 种类 → socketpair 核心或 net 核心、net EAGAIN/retry、固定槽）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t63` 用例、main 接线、五处 probe keep 集订正为 37 位并断言 op9/op10、`T61 G` 循环位更新。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
