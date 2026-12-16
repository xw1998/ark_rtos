# T64：io_uring 同步 opcode 扩展：ACCEPT / CONNECT（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T63 后本层 io_uring 已有 37 个同步 opcode 真实现（SOCKET 档 37 位，非 SOCKET 档 31 位），但 `ACCEPT(13)`/`CONNECT(16)` 仍落 `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t64_probe.c`～`t64_probe3.c`
实测补齐 `ACCEPT(13)`/`CONNECT(16)` 的受限真实现：复用本层 net socket 对象与 `SUB_ACCEPT`/`SUB_GETPEERNAME`/`SUB_CONNECT`
（沿用 syscall `lx_accept`/`lx_connect` 的地址与重放口径），叠加 io_uring 外壳规则（字段映射、prep 闸门与判序、
固定槽、file_index 安装、net pending 重放、诚实边界）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`IORING_REGISTER_PROBE` 实测
`op13.flags=0x1`、`op16.flags=0x1`、`op45.flags=0x1`，`last=62 opslen=63`）：

| 用例 | WSL 6.18 实测 | 本层现状（T63） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`ACCEPT=13`、`CONNECT=16` | WSL 头文件枚举与 probe 均确认 op13/op16 supported=1 且可提交 | `res=-EINVAL` | **做成真实现（仅 SOCKET 档）** |
| `ACCEPT` 字段与 prep 闸门 | `fd@4`=监听 fd；`addr@16`=sockaddr*；`off@8`=addrlen 指针；`rw_flags@28` 与 accept_flags 同字段，仅 `SOCK_NONBLOCK|SOCK_CLOEXEC` 合法；`len!=0` → `-EINVAL`(22)；`buf_index!=0` → `-EINVAL`；`rw_flags=1`（非法位）→ `-EINVAL`；`ioprio=1`/`addr3=1`/`splice_fd_in=1` 在 prep 被忽略（坏 fd 仍得 `-EBADF`(9)） | `-EINVAL` | **同：prep 校验 len/buf_index/accept_flags 非法位，先于 fd；ioprio/addr3 忽略；偏移 44 是 file_index 安装槽号** |
| `ACCEPT` 判序 | 坏 fd（任意 addr）→ `-EBADF`(9)（fd 先于地址）；pipe + 有效 addr 或 addr=0 → `-ENOTSOCK`(88)（种类先于地址）；地址/addrlen 检查失败 → `-EFAULT`(14) | `-EINVAL` | **同判序：prep → pick_file(-EBADF) → 种类(-ENOTSOCK) → 地址/addrlen(-EFAULT) → 接受** |
| `ACCEPT` 地址语义 | `addr!=0` 且 addrlen 指针为 NULL → `-EFAULT`；`addr=0x10` 坏指针 → `-EFAULT`；addrlen 指针=0x10 → `-EFAULT`；`addr=NULL` + 有效 addrlen 指针 → 成功且 **addrlen 不被写回**（al_in=0 保持 0）；`addr!=NULL` 成功 `*addrlen` 一律写成 **16**（al_in=0/2/16/100 均成功并回写 16） | syscall `lx_sock_addr_out` ua==0 时写 len=0 | **做成 WSL 语义：addr!=0 校验 16 字节地址与 4 字节 addrlen 指针后接受，成功写 16；addr==0 不读不写 addrlen** |
| `ACCEPT` 新 fd 与 accept_flags | 默认新 fd 阻塞且非 CLOEXEC；`accept_flags=SOCK_NONBLOCK|SOCK_CLOEXEC` 时新 fd `O_NONBLOCK=1`、`FD_CLOEXEC=1` | — | **同：按 flags 填 `sflags`/`lx_sock_fill`** |
| `ACCEPT` 固定槽 / file_index | `IOSQE_FIXED_FILE` 槽 0 监听 → 返回普通新 fd；`file_index=1..3`（1-based）安装进固定槽并回 `0`（覆盖原槽，CQE.flags=0）；非 FIXED 监听 fd + `file_index=1` 也安装并回 0；表满/`file_index=0xFFFFFFFF` → `-ENFILE`(23)；file_index 越界或 0-based 误用得 `-EINVAL` | T61 SOCKET 固定槽安装范式 | **支持：镜像 T61 SOCKET 口径（0xFFFFFFFF 恒 `-ENFILE`；无表 `-ENXIO`；fi>ff_n `-EINVAL`；成功装快照回 0 并回收临时 fd）** |
| `ACCEPT` 空队列非阻塞监听 | submit 成功但 enter 等待返回 `-1 errno=EINVAL(22)`，**无 CQE**（io_uring 挂 poll 等待连接） | — | **本层不做异步 poll 等待：net `EWOULDBLOCK` 映射 CQE `res=-EAGAIN`（边界 4）** |
| `CONNECT` 字段与 prep 闸门 | `fd@4`=fd；`addr@16`=sockaddr*；**`off@8`=addrlen 数值（不是指针）**；`len@24` 必须 0；`rw_flags@28` 必须 0；`ioprio@2` 必须 0；`buf_index@40` 必须 0；`file_index/splice_fd_in@44` 必须 0；`addr3@48` 忽略（坏 fd + addr3=1 → `-EBADF`）。任一 prep 字段非 0（含坏 fd + 有效 addr）→ `-EINVAL`，先于 fd 解析 | `-EINVAL` | **同：len/buf_index/ioprio/rw_flags/file_index 全 0 校验先于一切；addr3 忽略** |
| `CONNECT` 判序 | 坏 fd + `addr=0` → `-EFAULT`(14)（地址指针先于 fd）；坏 fd + 有效 addr + off=16/0/2/128 → `-EBADF`(9)（fd 先于 addrlen 范围）；pipe + 有效 addr → `-ENOTSOCK`(88)；pipe + addr=0 → `-EFAULT`；有效 fd + off=0/2 → `-EINVAL`；off=16/17/28/128 → 进入 connect（拒绝端口 `-ECONNREFUSED`(111)）；off=129 → `-EINVAL`（上限 128=sizeof(sockaddr_storage)）；有效 fd + addr=0 或 0x10 → `-EFAULT` | — | **同判序：prep → 地址指针/拷贝(-EFAULT) → pick_file(-EBADF) → 种类(-ENOTSOCK) → addrlen 范围 8..128(-EINVAL) → family(-EAFNOSUPPORT) → SUB_CONNECT** |
| `CONNECT` 实际行为 | 阻塞 connect 成功 → 0；已连再 connect → `-EISCONN`(106)；非阻塞 socket 成功 → 0；拒绝连接 → `-ECONNREFUSED`(111)；不支持 family(99) → `-EAFNOSUPPORT`(97) | syscall `lx_connect` 同口径 | **同：net 结果经 `lx_sock_errno` 映射；EINPROGRESS/EALREADY 非阻塞原样返回、阻塞按 `LX_SOCK_POLL_MS=10ms` 重放** |
| `CONNECT` 固定槽 | `IOSQE_FIXED_FILE` 槽 0 connect 成功 → 0；同表槽 1 指向同一已连接 socket → `-EISCONN`；FIXED + `file_index=1` → `-EINVAL`（prep 闸门先于一切） | — | **支持：pick_file 快照解析；file_index 由 prep 闸门拒绝** |
| 编译告警/档位 | — | 仅 SOCKET 档有 socket 对象 | **仅 SOCKET 档编入；SOCKET 档 probe 加 13/16（37→39 位）** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `ACCEPT(13)`/`CONNECT(16)` 两个同步 opcode，且只在 `ARKRTOS_USE_LINUX_SOCKET == 1` 档编译：
   SOCKET 档（socket/64/combo/sigio_socket/sigio_64）`lx_uring_op_supported` 多标 13、16（由 37 位变 39 位）；
   default/fork/sigio 三档 op13/op16 仍为 0（SQE 落 `res=-EINVAL`）。
2. 可监听/可连接对象只有 net socket（`LX_FD_SOCKET`），socketpair/pipe/console/file 等一律按种类判序回 `-ENOTSOCK`；
   本层没有 AF_UNIX listen/connect 对象，不新增。
3. net 能力沿用既有 `SUB_ACCEPT`/`SUB_GETPEERNAME`/`SUB_CONNECT`：只做一次请求一对一的轮询重放；
   `lx_sock_me_ok() < 0` → `-ENOSYS`；ACCEPT 回的 net 句柄须在 `1..255`，否则 `-EIO`；
   CONNECT 错误经 `lx_sock_errno` 映射（ENOTSUP→-ENOSYS，对不上号→-EIO）；
   `EINPROGRESS`/`EALREADY` 时非阻塞 socket 原样返回，阻塞 socket 走 `lx_sock_replay_ms(10ms)` 返回 `LX_RET_RETRY` 由 SVC 重放，不可重放时如实 `-EAGAIN` 进 CQE。
4. ACCEPT 空队列：WSL io_uring 挂 poll 等待连接（submit 后不立即出 CQE，探针 enter 等待超时/报错）；
   本层不做异步 poll 提交，net `EWOULDBLOCK` 直接映射为 CQE `res=-EAGAIN`（阻塞与非阻塞监听同此口径，不阻塞等待）。
5. ACCEPT 两步式（`SUB_ACCEPT` + 有地址时 `SUB_GETPEERNAME`）：沿用 syscall `lx_accept` 的 `s_sockctx.step/res/aux`
   记录「已接到的句柄 + 新 fd」，重放时跳过 ACCEPT 只补地址查询，不会重复接连接；
   GETPEERNAME 失败（非重放）时 best-effort `SUB_CLOSE` 关掉新句柄并释放 fd 槽；
   地址取回沿用既有「端口写 addr 偏移 0、IP 写 addr+4」的 `lx_sock_addr_fetch` 临时区口径。
6. ACCEPT 地址语义按 WSL 实测：`addr != 0` 时要求 `off`（addrlen 指针）非 0 且可读 4 字节、`addr` 可读 16 字节，
   否则 `-EFAULT`；输入 addrlen 数值不做容量校验（al=0/2 也成功），成功一律写回 `*addrlen=16`；
   `addr == 0` 时不读也不写 addrlen 指针。WSL 坏 addr 指针时 addrlen 被写 16 的副作用不复刻（本层只回 `-EFAULT`）。
7. ACCEPT `accept_flags@28` 只认 `SOCK_NONBLOCK|SOCK_CLOEXEC`，其它位在 prep 先于 fd 回 `-EINVAL`；
   新 fd 默认阻塞、非 CLOEXEC，带 flags 时按 T61 `lx_sock_fill` 填 `sflags`/`cloexec`；
   安装进固定槽时快照 `cloexec` 清 0（T61 SOCKET 同口径）。
8. ACCEPT `file_index@44` 安装镜像 T61 SOCKET 口径：1-based 槽号，`0xFFFFFFFF` 恒 `-ENFILE`（不做 ALLOC 找空槽），
   无固定表 `-ENXIO`，`fi > ff_n` `-EINVAL`；非 FIXED 监听 fd 带 `file_index` 同样可安装；安装前 `lx_uring_ff_clear`
   释放旧槽引用，快照装入新 fd 后回收临时 fd，返回 0；`file_index=0` 返回普通新 fd；覆盖监听槽后该槽不再是监听 socket。
9. CONNECT 字段按 WSL 实测：`off@8` 是 addrlen 数值而非指针；地址指针/内容拷贝先于 fd（`addr=0` 或坏指针 → `-EFAULT`，
   最多拷 128 字节），fd/种类之后才校验 `8 <= off <= 128`（越界 `-EINVAL`）；只认 `AF_INET`（否则 `-EAFNOSUPPORT`），
   8 字节即可解析 sockaddr_in 的 family/port/ip，其余字节忽略（与 `lx_sock_addr_in` 同口径）。
10. CONNECT prep 闸门：`len`/`buf_index`/`ioprio`/`rw_flags@28`/`file_index@44` 任一非 0 先于一切回 `-EINVAL`；
    `addr3` 忽略（WSL 实测坏 fd + addr3=1 得 `-EBADF`）；`IOSQE_FIXED_FILE` 从固定槽快照解析 fd 后走同一 SUB_CONNECT。
11. CONNECT net pending/EBUSY 经 `lx_sock_submit` 返回 `LX_RET_RETRY`：`lx_uring_enter` 不写该 SQE 的 CQE、不推进 sq_head，
    重放时从用户内存重读 SQE 再提交；EINPROGRESS 阻塞重放同 SVC 重放路径；不可重放时 `-EAGAIN` 进 CQE。
12. 旧 `T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` 段 probe keep 集与 `T61 G` 循环断言在本批订正为 39 位（SOCKET 档加 13、16），
    `T63 A` 计数同步由 37/36 订正为 39/38；不改系统调用号表、不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量
    `ci_gate`/`coverage_gate`（留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t64` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. probe 与档位：SOCKET 档 `REGISTER_PROBE` op13=1、op16=1（同时 op9/op10/op26/op27/op45=1），共 39 位（无 SELECT 38 位）；
   default/fork/sigio 档 op13=op16=0；`T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` keep 集 39 位并断言 op13/op16；`T61 G` 循环断言 39 位；`T63 A` 计数同步 39/38。
2. ACCEPT 成功面（net）：监听 socket fd + `g_net_handle=42`，`addr` 非空、`al_in=0`、`accept_flags=0` → `res==5`（新 fd），
   `SUB_ACCEPT` 一次（参数为监听句柄）且 `SUB_GETPEERNAME` 一次；新 fd `F_GETFD=0`、`F_GETFL` 无 `O_NONBLOCK`；
   回填 sockaddr 的 family=AF_INET、IP/端口正确，`*addrlen==16`（即使 al_in=0）。
   `accept_flags=SOCK_NONBLOCK|SOCK_CLOEXEC` 且 `addr=NULL` 时新 fd `FD_CLOEXEC=1`、`O_NONBLOCK=1`，且不调用 `SUB_GETPEERNAME`、
   `addrlen` 内存保持原值不被写回。
3. ACCEPT prep 与判序：`len=1`/`buf_index=1`/`accept_flags=1` 对坏 fd + `addr=0` 先回 `-EINVAL`；
   坏 fd（含 `addr=0`）→ `-EBADF`；pipe fd（`addr=0` 或有效 addr）→ `-ENOTSOCK`；
   有效监听 fd 且 `addr!=0`、`off=0` → `-EFAULT`；`addr=0x10` → `-EFAULT`；`off=0x10`（坏 addrlen 指针）→ `-EFAULT`；
   上述失败 `g_net_calls` 不增、不占 fd 槽；`ioprio=1`/`addr3=1` 忽略。
4. ACCEPT `file_index` 与固定槽：固定槽 0 为监听 socket 时 `IOSQE_FIXED_FILE` accept 返回普通新 fd；
   `file_index=1..n` 安装进对应槽并回 0（覆盖原槽），提取槽得到的新 fd 与 accepted net 句柄一致；
   非 FIXED 监听 fd + `file_index=1` 也可安装并回 0；`file_index=0xFFFFFFFF` → `-ENFILE`；无表 `file_index=1` → `-ENXIO`；
   有表 `fi > ff_n` → `-EINVAL`；带地址的 ACCEPT + `file_index` 安装同样回 0 且地址已回填。
5. ACCEPT 错误面与重放：ACCEPT 回句柄 0/300 → `-EIO` 且不吃 fd 槽；net EWOULDBLOCK（mock 用负句柄模拟）→ CQE `-EAGAIN` 且不占 fd；
   GETPEERNAME 失败（`g_net_rc=ARKRTOS_NET_EIO`）→ `-EIO`，best-effort `SUB_CLOSE` 关新句柄并释放 fd 槽（下一次 accept 仍得同一 fd）；
   `g_net_pending=1` 时首次 enter 挂起重放（不写 CQE、sq_head 不动、睡一个时间片），重放后 CQE 得新 fd 且 `SUB_ACCEPT` 共 2 次；
   `g_restart_rc=-1` 时如实 CQE `-EAGAIN`、不睡。
6. CONNECT 成功面：`fd`=net socket、`addr`=sockaddr_in(127.0.0.1:8080)、`off=16`、`len=0`、`rw_flags=0` → `res==0`，
   `SUB_CONNECT` 一次且参数为 net 句柄 / host order IP / host order 端口；net 回 `EISCONN` → `-EISCONN`；回 `ECONNREFUSED` → `-ECONNREFUSED`；
   非阻塞 socket 在 net 回 `EINPROGRESS` 时 `-EINPROGRESS` 且不睡；阻塞 socket 遇 `EINPROGRESS` 登记重放（`LX_RET_RETRY`），
   重放 `g_net_rc=0` 后 CQE `0` 且 `SUB_CONNECT` 共 2 次。
7. CONNECT prep 闸门：坏 fd + `len=1`/`buf_index=1`/`ioprio=1`/`rw_flags=1`/`file_index=1` 均先回 `-EINVAL` 且 `g_net_calls` 不增；
   `addr3=1` + 坏 fd → `-EBADF`（忽略）；`addr3=1` + 有效 fd 成功连接。
8. CONNECT 判序与地址面：坏 fd + `addr=0` → `-EFAULT`；坏 fd + 有效 addr + `off=16/0/2/128` → `-EBADF`；
   pipe fd + 有效 addr → `-ENOTSOCK`；pipe fd + `addr=0` → `-EFAULT`；有效 fd + `off=0/2/7/129` → `-EINVAL`；
   有效 fd + `off=8/16/128` → 成功连接；有效 fd + `addr=0` 或 `0x10` → `-EFAULT`；family=99 → `-EAFNOSUPPORT`；
   上述失败 `g_net_calls` 不增。
9. CONNECT 固定槽：`REGISTER_FILES` 注册 net socket 后 `IOSQE_FIXED_FILE` 槽 0 connect → 0，`SUB_CONNECT` 用注册时的句柄；
   同表槽 1 指向同一 socket 再次 connect → `-EISCONN`；FIXED + `file_index=1` → `-EINVAL`；FIXED 槽越界 → `-EBADF`。
10. CONNECT net pending/EBUSY 重放：`g_net_pending=1` 首次 enter 挂起（不写 CQE、sq_head 不动、睡一个时间片），
    重放后 CQE `0` 且 `SUB_CONNECT` 共 2 次；`g_restart_rc=-1` 且阻塞 `EINPROGRESS` → CQE `-EAGAIN`、不睡。
11. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；`linux_abi_gate` 14 passed / 0 failed；
    `warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
12. 不得假接收连接：ACCEPT 返回新 fd 后该 fd 必须确实登记了 net 句柄（用 `GETSOCKNAME` 断言交回的句柄等于 mock 给的新句柄），
    并可通过 fcntl 验证阻塞/CLOEXEC；不得只返回 fd 号不建槽。
13. 不得假回填地址：ACCEPT `addr!=0` 返回成功后用户 sockaddr 必须真被写成 16 字节 sockaddr_in（family/port/ip 全部核对），
    `*addrlen` 必须写成 16；`addr==NULL` 时绝不能改动用户 addrlen 内存。
14. 不得忽略 prep 或颠倒判序：ACCEPT `len=1`/`buf_index=1`/非法 accept_flags 对坏 fd + `addr=0` 必须 `-EINVAL`；
    CONNECT `len`/`buf_index`/`ioprio`/`rw_flags`/`file_index` 任一非 0 对坏 fd + 有效 addr 必须 `-EINVAL`；
    CONNECT 坏 fd + `addr=0` 必须 `-EFAULT` 而不是 `-EBADF`；坏 fd + 有效 addr + `off=16` 必须 `-EBADF` 而不是 `-EINVAL`；
    pipe + `addr=0` 必须按地址先于种类回 `-EFAULT`；不得把 prep 字段当忽略字段。
15. 不得跳过地址校验：ACCEPT `addr!=0 && off==0`、`addr=0x10`、addrlen 指针=0x10 必须 `-EFAULT`；
    CONNECT 有效 fd + `off=0/2/129` 必须 `-EINVAL`，`addr=0`/`0x10` 必须 `-EFAULT`，非 AF_INET 必须 `-EAFNOSUPPORT`。
16. 不得泄漏/错扣 fd 与 net 句柄：ACCEPT 句柄越界回 `-EIO`、GETPEERNAME 失败回错误时临时 fd 槽必须归还（下一次仍得同一 fd）
    且失败路径 `SUB_CLOSE` 只在新句柄已拿到时发；CONNECT 失败不占 fd 槽。
17. 不得丢重放语义：net pending 时 `LX_RET_RETRY` 不能被当 CQE.res 写出、不能推进 sq_head、不能写 CQE；
    重放后结果与 user_data 不丢且 net 请求次数正确（ACCEPT/CONNECT 各恰为 2）；不可重放时如实 `-EAGAIN` 进 CQE、不睡。
18. 不得固定槽退化：无表/越界 FIXED 必须 `-EBADF`；ACCEPT `file_index=1..n` 必须安装进真实固定槽（提取后句柄一致、可收发）；
    `file_index=0xFFFFFFFF` 必须 `-ENFILE`；不得偷用 fd 0 或当前 fd 表；覆盖监听槽后按固定槽快照生效。
19. 不得在非 SOCKET 档露出 op13/op16 或引入编译告警：default 档 probe op13=op16=0；`warn_gate` OK；
    不改系统调用号表、不碰 17 个 WIP 文件。
20. 不得改红既有断言：`t_socket`、`t_socketpair`、`t_sendmsg`、`t_recvmsg`、`t_t61`、`t_t62`、`t_t63` 既有断言 0 failed；
    既有 probe keep 集 39 位订正不得破坏其余位断言。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_ACCEPT(13)`/`LX_URING_OP_CONNECT(16)` 常量；
  `lx_uring_op_supported`（SOCKET 档加 op13/op16，37→39 位）；`lx_uring_exec` 的 `ACCEPT(13)`/`CONNECT(16)` case
  （prep/判序/地址与 addrlen、固定槽与 file_index 安装、两类 net 请求重放、失败清理；复用 `lx_sock_fill`/
  `lx_sock_addr_fetch`/`lx_sock_addr_out`/`lx_sock_submit`/`lx_sock_replay_ms`/`lx_uring_ff_clear`）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t64` 用例、main 接线、五处 probe keep 集与 `T61 G` 订正为 39 位并断言 op13/op16、
  `T63 A` 计数订正为 39/38。
- 路线图 §3/§3.1/§3.2/§3.4/§4/§7 与 `docs/已知限制.md` 回填。
