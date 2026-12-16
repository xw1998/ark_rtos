# T65：io_uring 同步 opcode 扩展：SEND_ZC / SENDMSG_ZC（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T64 后本层 io_uring 已有 39 个同步 opcode 真实现（SOCKET 档 39 位，无 SELECT 38 位；非 SOCKET 档 38 位），
但 socket 发送族里 `SEND_ZC(47)`/`SENDMSG_ZC(48)` 仍落 `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t65_probe.c`～`t65_probe4.c`
实测补齐 `SEND_ZC(47)`/`SENDMSG_ZC(48)` 的受限真实现：复用本层 net socket 发送路径（`lx_sock_submit`/`lx_sock_replay`）
与 T63 `lx_msg_read`（msghdr 解析），新增 **每条 SQE 两条 CQE**（结果 CQE `flags=IORING_CQE_F_MORE(0x2)` +
通知 CQE `flags=IORING_CQE_F_NOTIF(0x8)`，同 `user_data`）的写出支持，叠加 WSL 实测的字段映射、prep 闸门与判序、诚实边界。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`IORING_REGISTER_PROBE` 实测
`probe[8+64*8]`、`nr_args=64`，entries 起始 `probe+16` 每项 8 字节，`last=62 opslen=63`，opcode 47/48 的 supported 位=1）：

| 用例 | WSL 6.18 实测 | 本层现状（T64） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`SEND_ZC=47`、`SENDMSG_ZC=48` | WSL 头文件枚举与 probe 均确认 op47/op48 supported=1 且可提交 | `res=-EINVAL` | **做成真实现（仅 SOCKET 档）** |
| CQE 模式（两者同） | 成功/失败均产生 **两条 CQE**：第一条 `res=结果(字节数或负 errno)`、`flags=0x2 (F_MORE)`；第二条 `res=0`、`flags=0x8 (F_NOTIF)`；两条 `user_data` 相同 | 本层每 SQE 恒写 1 条 CQE、`flags` 恒 0 | **新增：exec 返回双 CQE 语义，enter 写主 CQE 带 flags 并随后写通知 CQE；`user_data` 复用同一值** |
| `SEND_ZC` 字段 | `fd@4`=fd；`addr@16`=buf；`len@24`=len；`rw_flags@28`=msg_flags（任意值接受，0xdead/0x80000000 到 tcp 均成功）；`ioprio@2`=zc flags，合法位掩码仅 `0x1|0x4|0x8 = 0xD`（POLL_FIRST=1、FIXED_BUF=4、REPORT_USAGE=8），其它位 → 第一条 CQE `-EINVAL(22)` 带 F_MORE+NOTIF；`off@8`/`buf_index@40`/`file_index@44` **忽略**（坏 fd 非 0 仍 `-EBADF(9)`；有效 tcp 非 0 仍成功） | `-EINVAL` | **同：prep 只校验 ioprio 非法位与 addr3/personality；off/buf_index/file_index 忽略** |
| `SEND_ZC` addr3/personality | `addr3@48` 非 0 或 `personality@42` 非 0 → **单条 CQE `-EINVAL`、flags=0、无通知** | — | **同：prep 先于一切，回单条 CQE `-EINVAL` flags=0（不进双 CQE 模式）** |
| `SEND_ZC` 判序/错误（均带 F_MORE+NOTIF） | 坏 fd（含 `addr=0`/`len=0`）→ `-EBADF(9)`；pipe fd（含 `addr=0 len=0`）→ `-ENOTSOCK(88)`；socketpair（STREAM/DGRAM、len=0/5）→ `-EOPNOTSUPP(95)`（ioprio 非法位先在 prep 回 `-EINVAL`）；有效 tcp + `addr=0 len=5` 或 `addr=0x10` → `-EFAULT(14)`；`addr=0 len=0` 与 `len=0` → 成功 0（两条 CQE）；`len=0xffffffff` 坏 fd → `-ENOMEM(12)`（WSL 特异，不复刻） | — | **同判序：prep(ioprio/addr3/personality) → pick_file(-EBADF) → 种类(-ENOTSOCK / socketpair -EOPNOTSUPP) → 长度与缓冲区：`len==0` 成功 0；`len>0.5` 非空 buf 不可读 → `-EFAULT` → net SUB_SEND** |
| `SEND_ZC` `len>0xFFFF` 边界 | WSL 无此限制（内核分片） | T62 SEND 有 `want > 0xFFFF → -EMSGSIZE(90)` | **沿用 T62 本层 SUB_SEND 口径：`len > 0xFFFF` → 主 CQE `-EMSGSIZE` + 通知 CQE（边界 4）** |
| `SEND_ZC` ioprio 语义 | `0x1 POLL_FIRST`：tcp 成功与普通相同；`0x4 FIXED_BUF`：tcp 未注册缓冲 → `-EFAULT`（第二条 CQE 0）；`0x4 + buf_index=1` → 同样 `-EFAULT`；`0x8 REPORT_USAGE`：成功第二条 CQE `res=-2147483648 (0x80000000)`；`0xc(4\|8)`、`0xd` → 第一条 `-EFAULT`、第二条 `-2147483648` | 本层固定缓冲表 `s_uring.bv/bufs_n`（最大 4） | **同：POLL_FIRST 接受无额外语义；FIXED_BUF 用本层已注册固定缓冲表（`buf_index` 越界/表空 → 主 CQE `-EFAULT`），未注册 → `-EFAULT`；REPORT_USAGE 时通知 CQE `res=0x80000000`（有固定缓冲也按本层 `-EFAULT` 失败时通知仍报 0x80000000）** |
| `SEND_ZC` 实际发送 | tcp `addr=buf len=5` 成功 `res=5` 且对端 recv 收到 `hello`（本层以内核缓冲拷贝发送实现，无 NIC 零拷贝） | T62 SEND 同路径 | **同：走 net `ARKRTOS_NET_SUB_SEND`，对端真收到字节；返回真实发送字节数** |
| `SEND_QZ` 错误传回 | socketpair 一律 `-EOPNOTSUPP`（WSL AF_UNIX 不支持 zerocopy） | — | **同：socketpair 走 `-EOPNOTSUPP` 双 CQE，不发送** |
| `SENDMSG_ZC` 字段 | `fd@4`=fd；`addr@16`=msghdr*；`len@24` **完全忽略**（len=0/2/5/0x80000000/0xffffffff 坏 fd 均 `-EBADF`；有效 tcp len=0/2/5 都成功发送）；`off@8` 非 0 → `-EINVAL` 带 F_MORE+NOTIF；`file_index@44` 非 0 → `-EINVAL` 带 F_MORE+NOTIF；`ioprio` 非法位（0xdead/0x10）→ `-EINVAL` 带 F_MORE+NOTIF，合法 1/8 可达 fd；`buf_index@40`/`rw_flags@28` 忽略（任意 rw_flags 坏 fd → `-EBADF`；buf_index=1 坏 fd → `-EBADF`）；`addr3@48`/`personality` 非 0 → 单条 CQE `-EINVAL` flags=0 无通知 | `-EINVAL` | **同：prep 校验 off/file_index/ioprio 非法位 + addr3/personality 单条；len/buf_index/rw_flags 忽略** |
| `SENDMSG_ZC` 判序 | `addr=0`/`0x10` → `-EFAULT`（带 F_MORE+NOTIF，**先于 fd**：坏 fd + addr=0 也 `-EFAULT`）；坏 fd（addr 有效、含 len 任意）→ `-EBADF`；pipe → `-ENOTSOCK`；socketpair → `-EOPNOTSUPP`（带 F_MORE+NOTIF）；有效 tcp 成功发送 5 字节且 recv 收到 | T63 SENDMSG：`lx_msg_read` 先于 pick_file | **同：prep → `lx_msg_read(addr)`(-EFAULT) → pick_file(-EBADF) → 种类(-ENOTSOCK / socketpair -EOPNOTSUPP) → net SUB_SEND** |
| `SENDMSG_ZC` ioprio | `ioprio=8` 成功第二条 `-2147483648`；`ioprio=4 buf_index=1` → 第一条 `-EFAULT`（第二条 0） | — | **同 SEND_ZC：采用同一 ioprio 规则（messaging 由 msghdr 提供，FIXED_BUF 仍按固定缓冲表校验；合法掩码 0xD）** |
| 编译告警/档位 | — | 仅 SOCKET 档有 net socket 路径 | **仅 SOCKET 档编入；SOCKET 档 probe 加 47/48（39→41 位，无 SELECT 40 位）** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `SEND_ZC(47)`/`SENDMSG_ZC(48)` 两个同步 opcode，且只在 `ARKRTOS_USE_LINUX_SOCKET == 1` 档编译：
   SOCKET 档（socket/64/combo/sigio_socket/sigio_64）`lx_uring_op_supported` 多标 47、48（由 39 位变 41 位，无 SELECT 40 位）；
   default/fork/sigio 三档 op47/op48 仍为 0（SQE 落 `res=-EINVAL`）。
2. **不是硬件零拷贝**：本层沿用内核缓冲拷贝发送（`ARKRTOS_NET_SUB_SEND` 一次提交），没有固定缓冲 pin、没有 NIC DMA 零拷贝；
   通知 CQE（F_NOTIF）在发送完成/拷贝完成后立即写出（不延迟到 NIC 真正释放缓冲），与 `res` CQE 连续两条、同一 `user_data`。
3. `REPORT_USAGE(8)` 仅把通知 CQE 的 `res` 置为 `0x80000000`（WSL 实测的 usage 编码值，表示 ZC_COPIED 类），
   不返回完整的 `io_uring_zbuf_usage` 统计结构；`POLL_FIRST(1)` 接受但无额外语义（与 WSL tcp 成功结果相同）。
4. `FIXED_BUF(4)` 沿用本层固定缓冲表 `s_uring.bv`（`LX_URING_FIXED_BUFS_MAX=4`）：表空或 `buf_index` 越界按 `-EFAULT`；
   WSL 对已注册缓冲可成功发送的路径本层若固定表项不可用同样 `-EFAULT`；`FIXED_BUF` 失败时通知 CQE `res=0`（REPORT_USAGE 同置时 `0x80000000`）。
5. `SEND_ZC` 的 `len > 0xFFFF` 沿用 T62 SEND 的本层 `SUB_SEND` 上限回主 CQE `-EMSGSIZE`（WSL 内核可分片，不复刻）；
   `SEND_ZC` `len=0xffffffff` 坏 fd 的 WSL `-ENOMEM` 特异行为不复刻，按 pick_file 先回 `-EBADF`。
6. socketpair 按 WSL 实测一律回主 CQE `-EOPNOTSUPP` + 通知 CQE（不发送）；pipe/console/file 等非 socket 对象回 `-ENOTSOCK` + 通知；
   本层 net socket 之外的 `LX_FD_SOCKET` 同走 net 路径。
7. `SEND_ZC` 的 net 路径复用 T62 SEND 的同步重放语义：`lx_sock_submit` 遇 `ARKRTOS_NET_EPENDING||EBUSY` 走
   `lx_sock_replay`（`LX_RET_RETRY`），`lx_uring_enter` 不写任何 CQE（包括不预先写主 CQE）、不推进 sq_head 与 cq_tail，
   重放后正常写出两条 CQE；`EAGAIN` 且非阻塞 socket 或 `rw_flags & LX_MSG_DONTWAIT` → 主 CQE `-EAGAIN` + 通知 CQE；
   不可重放时如实 `-EAGAIN` 进 CQE；`MSG_DONTWAIT` 时 `SUB_SEND` 返回前不等待。
8. `SEND_ZC` 只校验实际发送长度 `len` 读取（`addr` 不可读且 `len>0` → `-EFAULT`，先于 net 提交，不占 net 调用）；
   `len==0` 时 `addr==0` 也成功 0（WSL 实测），不发 net 请求。
9. `SENDMSG_ZC` 的 msghdr 解析复用 T63 `lx_msg_read`（`addr` 拷贝先于 fd；坏 `addr` → `-EFAULT` 带双 CQE）；
   `msg_iov`/`msg_iovlen` 总长度沿用 `lx_msg_read` 口径，`len@24` 完全忽略；`off!=0` 与 `file_index!=0` 在 prep 先于 fd 回 `-EINVAL` 双 CQE；
   `buf_index`/`rw_flags` 忽略；`addr3`/`personality` 非 0 → 单条 CQE `-EINVAL` flags=0 无通知。
10. `SEND_ZC`/`SENDMSG_ZC` 的 prep 非法位判定口径一致：`personality@42 != 0`（本层无 personality 支持）与 `addr3@48 != 0` 先于一切
    回单条 CQE `-EINVAL` flags=0（不进双 CQE 模式）；`ioprio` 合法掩码 `0xD`（其它位 → 主 CQE `-EINVAL` + 通知 CQE，先于 fd）。
11. CQE 双条写出与既有 CQ 满/溢出语义一致：主 CQE 与通知 CQE 都检查 `(cq_tail - cq_head) >= cq_entries`，
    CQ 满时计入 overflow（`cq_va+16`）不写出；每次写 CQE 后 `lx_uring_notify(oi)`（T52 eventfd 通知）照旧；
    主 CQE `flags` 由原来的恒 0 扩展为可置 `F_MORE(0x2)`；通知 CQE `flags=0x8 (F_NOTIF)`、`res` 为 0 或 `0x80000000`。
12. 旧 `T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` 段 probe keep 集与 `T61 G` 循环断言在本批订正为 41 位（SOCKET 档加 47、48），
    `T63 A`/`T64 A` 计数同步由 39/38 订正为 41/40；不改系统调用号表、不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量
    `ci_gate`/`coverage_gate`（留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t65` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. probe 与档位：SOCKET 档 `REGISTER_PROBE` op47=1、op48=1（同时 op9/op10/op13/op16/op26/op27/op45=1），共 41 位（无 SELECT 40 位）；
   default/fork/sigio 档 op47=op48=0（提交 op47/op48 得单条 CQE `-EINVAL` flags=0，不含通知条）；`T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H`
   keep 集 41 位并断言 op47/op48；`T61 G` 循环断言 41 位；`T63 A`/`T64 A` 计数同步 41/40。
2. SEND_ZC 成功面（net）：net socket fd + `g_net_rc=0`、`g_net_full=0`，SQE `fd/addr=buf(len=5 内容 "hello")/len=5/rw_flags=0/ioprio=0/user_data=0x4465` →
   提交后 CQ 出 **2 条 CQE**：`cqe0.res==5`、`cqe0.flags==0x2`、`cqe0.user_data==0x4465`；`cqe1.res==0`、`cqe1.flags==0x8`、`cqe1.user_data==0x4465`；
   `cq_tail` 推进 2；`g_net_calls==1` 且 op 为 `ARKRTOS_NET_SUB_SEND`、参数含 net 句柄/addr/len；再经 `RECV`(27) 同环读取对端/或 mock 回读验证 payload 字节一致。
3. SEND_ZC 空长度与错误面：有效 net socket `len=0`（`addr=0` 或有效）→ 两条 CQE `0`+`0`（flags 0x2/0x8），`g_net_calls` 不增；
   `addr=0 len=5` 或 `addr=0x10` → 主 CQE `-EFAULT` + 通知 CQE 0（flags 0x2/0x8），`g_net_calls` 不增；
   坏 fd（`addr=0`/`len=0`/`buf_index=1`/`file_index=1`/`off=1`）→ `-EBADF` + 通知；pipe fd → `-ENOTSOCK` + 通知；socketpair STREAM/DGRAM → `-EOPNOTSUPP` + 通知且不发送。
4. SEND_ZC prep 闸门与判序：坏 fd + `addr3=1` 或 `personality=1` → **单条** CQE `-EINVAL` flags=0（无通知）；坏 fd + `ioprio=0xdead`/`0x10`/`0x2` →
   主 CQE `-EINVAL` + 通知 CQE（两条）；合法 ioprio 掩码 `0x1/0x4/0x8/0x5/0x9/0xc/0xd` 不因 ioprio 回 `-EINVAL`；
   `ioprio=1` 有效 fd 成功发送；`ioprio=4` 未注册固定缓冲 → 主 CQE `-EFAULT` + 通知（第二条 0）；`ioprio=8` 成功且通知 CQE `res==0x80000000`；
   `ioprio=0xc` → 主 `-EFAULT` + 通知 `0x80000000`；`rw_flags=0xdead`/`0x80000000` 有效 fd 成功发送（忽略校验）；`IOSQE_IO_LINK` 坏 fd 仍 `-EBADF`+通知。
5. SEND_ZC 固定缓冲：`REGISTER_BUFFERS` 注册一块缓冲后 `ioprio=4`（`buf_index=0`，`addr` 可读）按本层固定表路径成功（`res==len` + 通知 0）；
   未注册表 `ioprio=4` → `-EFAULT` + 通知；`ioprio=4 buf_index=4` 越界 → `-EFAULT` + 通知。
6. SEND_ZC net 重放与错误：`g_net_pending=1` 首次 enter 挂起重放（不写任何 CQE、`sq_head` 不动、`cq_tail` 不动、睡一个时间片），
   重放后两条 CQE `5`/`0` 且 `SUB_SEND` 共 2 次；`g_restart_rc=-1` 阻塞 socket 且 `g_net_rc=EAGAIN/EWOULDBLOCK` → 主 CQE `-EAGAIN` + 通知、不睡；
   非阻塞 socket（`T_O_NONBLOCK`）`EWOULDBLOCK` → `-EAGAIN` + 通知；`rw_flags=MSG_DONTWAIT` 非阻塞语义 `-EAGAIN` + 通知；
   `len=0x10000` → 主 CQE `-EMSGSIZE` + 通知。
7. SENDMSG_ZC 成功面：构建 msghdr（单 iovec 指向 "hello" 5 字节，`msg_name=0`）`len@24=0`/`2`/`5` 均成功发送 5 字节，
   每条 SQE 出两条 CQE（`res==5`+flags 0x2，`res==0`+flags 0x8，同 user_data），`SUB_SEND` 参数为 iovec 汇总长度；
   `off=1`/`off=0xFFFFFFFF`/`file_index=1`/`ioprio=0xdead` 坏 fd → 主 CQE `-EINVAL` + 通知（先于 fd）；`buf_index=1` 坏 fd → `-EBADF` + 通知；
   `rw_flags=0xdead` 坏 fd → `-EBADF` + 通知（忽略校验）；`len@24=0x80000000`/`0xffffffff` 坏 fd → `-EBADF` + 通知（len 忽略）；`addr3=1`/`personality=1` 坏 fd → 单条 CQE `-EINVAL` flags=0。
8. SENDMSG_ZC 判序与错误：坏 fd + `addr=0`/`0x10` → 主 CQE `-EFAULT` + 通知（地址读取先于 fd）；pipe → `-ENOTSOCK` + 通知；
   socketpair → `-EOPNOTSUPP` + 通知；`ioprio=8` 成功时通知 CQE `res==0x80000000`；`ioprio=4` 未注册 → 主 `-EFAULT` + 通知 0；
   `msg_iov` 不可读/坏 msghdr 指针 → `-EFAULT` + 通知；有效 tcp 成功发送且对端收到 5 字节。
9. 双 CQE 与既有单 CQE 的对账：正常单 CQE 的 opcode（如 NOP/READ/WRITE/SEND 等）仍只写 1 条且 `flags==0`；
   `t62_one_ex`/`t19_cqe_res` 既有断言 0 failed；CQ 满（`cq_entries` 仅留 1 槽）时主 CQE 写出、通知 CQE 计入 overflow（`cq_va+16` 增 1）且不越界写；
   eventfd 通知在双条写出后 `EPOLLIN`/read 值为 2 或非 0（按既有 notify 口径，至少触发一次）。
10. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；`linux_abi_gate` 14 passed / 0 failed；
    `warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
11. 不得只回一条 CQE：SEND_ZC/SENDMSG_ZC 除 addr3/personality 单条 `-EINVAL` 外，成功与一切后置错误都必须恰好两条 CQE
    （主 `flags=0x2`、通知 `flags=0x8`、同 `user_data`），不得把通知条省略。
12. 不得把通知 CQE 的 `res` 当发送结果：成功面必须 `cqe0.res==真实发送字节数`、`cqe1.res==0`（REPORT_USAGE 时 `0x80000000`）；
    不得把 `0x80000000` 写到主 CQE，也不得把 `F_NOTIF` 标到主 CQE 上。
13. 不得假发送：SEND_ZC/SENDMSG_ZC 回 `res==5` 时必须真调用 `ARKRTOS_NET_SUB_SEND`（`g_net_calls` 增 1 且参数长度/地址正确），
    且用户缓冲字节内容原样传入；socketpair 路径必须不调用 net 且回 `-EOPNOTSUPP`；不得只回字节数不提交发送。
14. 不得忽略 prep 或颠倒判序：SEND_ZC 坏 fd + `ioprio=0xdead`/`0x10` 必须以 `-EINVAL`+通知（不是 `-EBADF`）；
    `addr3=1`/`personality=1` 必须**单条** `-EINVAL` flags=0（不能多写通知条、不能走双条）；SENDMSG_ZC 坏 fd + `off=1`/`file_index=1`/`ioprio=0xdead`
    必须 `-EINVAL`+通知，坏 fd + `addr=0` 必须 `-EFAULT`+通知（不是 `-EBADF`），坏 fd + `buf_index=1`/`rw_flags=0xdead`/`len=0xffffffff` 必须 `-EBADF`+通知。
15. 不得跳过缓冲区校验：SEND_ZC 有效 fd + `addr=0 len=5`、`addr=0x10` 必须 `-EFAULT`+通知；`len==0` 且 `addr=0` 必须成功 0；
    `ioprio=4` 未注册固定缓冲必须 `-EFAULT`+通知（不得悄悄按普通 buf 发送成功）。
16. 不得丢重放语义：`LX_RET_RETRY` 时不得提前写主 CQE 或通知 CQE、不得推进 `sq_head`/`cq_tail`；重放后两条 CQE 完整且 `user_data` 一致，
    `SUB_SEND` 恰 2 次；不可重放如实 `-EAGAIN`+通知、不睡。
17. 不得破坏单 CQE 既有语义或 CQ 溢出：既有 opcode 仍单条且 flags=0；双条写出必须做 CQ 满检查，不得越界写 CQ 或丢 overflow 计数；
    不得改坏 `lx_uring_notify` 的 eventfd 通知。
18. 不得在非 SOCKET 档露出 op47/op48 或引入编译告警：default 档 probe op47=op48=0、提交 op47 得单条 `-EINVAL` flags=0；
    `warn_gate` OK；不改系统调用号表、不碰 17 个 WIP 文件。
19. 不得改红既有断言：`t_sendmsg`、`t_recvmsg`、`t_socket`、`t_socketpair`、`t_t61`、`t_t62`、`t_t63`、`t_t64` 既有断言 0 failed；
    既有 probe keep 集 41 位订正不得破坏其余位断言。
20. 不得把 `SENDMSG_ZC` 的 `len@24` 当发送长度：msghdr 有效且 len@24 任意（0/2/0xffffffff）时均按 msghdr iovec 长度发送；
    不得因 len@24 非 0 回 `-EINVAL` 或 `-EMSGSIZE`；`SEND_ZC` 的 `off/buf_index/file_index` 必须忽略（坏 fd 仅回 `-EBADF`）。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_SEND_ZC(47)`/`LX_URING_OP_SENDMSG_ZC(48)` 常量与 CQE 标志常量
  `LX_URING_CQE_F_MORE(0x2u)`/`LX_URING_CQE_F_NOTIF(0x8u)`；`lx_uring_t` 增加额外 CQE 状态字段（通知 res 与计数）并在 `lx_uring_reset` 清零；
  `lx_uring_op_supported`（SOCKET 档加 op47/op48，39→41 位）；`lx_uring_enter` 主循环扩展双 CQE 写出（主 CQE flags、通知 CQE、溢出口径、notify、`LX_RET_RETRY` 清理）；
  `lx_uring_exec` 的 `SEND_ZC(47)`/`SENDMSG_ZC(48)` case（prep/判序/固定缓冲/msghdr、复用 `lx_msg_read`/`lx_sock_submit`/`lx_sock_replay`/
  `lx_uring_pick_file`、socketpair `-EOPNOTSUPP`）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t65` 用例、main 接线、五处 probe keep 集与 `T61 G` 订正为 41 位并断言 op47/op48、
  `T63 A`/`T64 A` 计数订正为 41/40。
- 路线图 §3/§3.1/§3.2/§3.4/§4/§7 与 `docs/已知限制.md` 回填。
