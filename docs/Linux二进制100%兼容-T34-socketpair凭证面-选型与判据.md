# T34：socketpair 凭证面——SO_PASSCRED 自动 SCM_CREDENTIALS 与 SO_PEERCRED（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T31 给 socketpair 做了 `sendmsg`/`recvmsg` 的 `SCM_RIGHTS`/`SCM_CREDENTIALS` 显式控制消息，
T33 文档把「没有 `SO_PASSCRED` 自动补凭证」留作边界——就是这一批。
Linux 上 `net/unix/af_unix.c` 的 `maybe_add_creds()` 在**发送端或接收端任一端**置了
`SOCK_PASSCRED` 时，会给 skb 自动补上 `{task_tgid(current), 0, 0}`；而接收侧
`__scm_recv_common()` 只在**接收端自身** `SOCK_PASSCRED` 置位时才在控制消息里交付一条
`SOL_SOCKET`/`SCM_CREDENTIALS`（缓冲不够或无 `msg_control` 时置 `MSG_CTRUNC`；发送端单独置位
在接收端不可见——已对照 `include/net/scm.h` 订正，见判据 7/9）；同时 `getsockopt(SOL_SOCKET, SO_PEERCRED)` 返回创建这对 socket 时记录的对端
`struct ucred`（12 字节）。本批按 `af_unix.c`/`net/core/scm.c`/`net/core/sock.c` 的判序把
`SO_PASSCRED`(16)、`SO_PEERCRED`(17) 两个 `setsockopt`/`getsockopt` 号接上，并让自动凭证
与既有的显式 `SCM_CREDENTIALS`/`SCM_RIGHTS` 共存（`__scm_recv_common` 先写凭证，再
`scm_detach_fds` 写 fd）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（判据永远是 §2 那四条，这张表只排期）

| 候选 | 现状 | 本批判定 | 理由（对着内核源码） |
|------|------|---------|--------------------|
| `setsockopt(SOL_SOCKET, SO_PASSCRED)`（16） | `lx_sp_op_local` `case 4u` 一律 `-ENOPROTOOPT` | **改（受限真实现）** | `net/core/sock.c` `sock_setsockopt()`：`if (optlen < sizeof(int)) return -EINVAL;` 再 `copy_from_user(&val, optval, 4)` 失败 `-EFAULT`；`assign_bit(SOCK_PASSCRED, &sock->flags, val != 0)`——标志按 **socket 端点**记（socketpair 两端各算一个 socket），成功返回 0。本层 `lx_sp_t` 加按端点位（与 `shut_rd`/`shut_wr` 同用 `lx_sp_epbit(ep)`）。其他 `level != SOL_SOCKET` 仍 `-ENOPROTOOPT` |
| `getsockopt(SOL_SOCKET, SO_PASSCRED)`（16） | `case 5u` 只认 TYPE/DOMAIN/ERROR，其余 `-ENOPROTOOPT` | **改（受限真实现）** | `sock.c` `sock_getsockopt()`：先从 `lenp` 读 `int len`（坏指针 `-EFAULT`），`len < 0` `-EINVAL`，`len = min(len, 4)`，`copy_to_user` 成功写 `!!test_bit(SOCK_PASSCRED)`，再写回 `len`（0 长度允许、不写数据） |
| `getsockopt(SOL_SOCKET, SO_PEERCRED)`（17） | 同上 `-ENOPROTOOPT` | **改（受限真实现）** | `sock.c` 取 `sock->sk->sk_peer_cred`（创建时 `init_peercred` 记 `task_tgid(current)` 与 euid/egid）；`len = min(len, 12)`，`copy_to_user(len)` 后写回 `len`；`len < 0` `-EINVAL`。本层 socketpair 由当前任务创建，两端 peercred 都是 `{arkrtos_current_task_id, 0, 0}` |
| `setsockopt` 的其它 opt（`SO_REUSEADDR`/`SO_SNDBUF` 等） | 一律 `-ENOPROTOOPT` | **不动** | 本批只接凭证面两个号，不顺手扩 `SO_*`（避免搅动 AF_INET 侧 `lx_setsockopt` 既有断言） |
| 发送侧自动补凭证（`maybe_add_creds`） | 只有显式 `SCM_CREDENTIALS` 被校验后**丢弃**（`lx_cmsg_parse_send` 只校验不保存） | **改（受限真实现）** | `af_unix.c`：`unix_stream_sendmsg`/`unix_dgram_sendmsg` 先 `scm_send()`；写入 skb（stream）或入队（dgram）后调 `maybe_add_creds(skb, sock, other)`——若 skb 尚无 pid 且 `unix_passcred_enabled(sock, other)`（**发送端或接收端任一** `SOCK_PASSCRED` 置位，或对端无 socket）则填 `{task_tgid(current), 0, 0}`。注意普通 `write`/`send`/`sendto` 也走同一路径（`send` 调 sendmsg；`unix_stream_write` 经 `sock_sendmsg`），所以置了 `SO_PASSCRED` 后不带 `msg_control` 的普通写也带凭证。**但发送端单独置位在 Linux 上对接收端不可见**——接收端 cmsg 输出还受下面的接收端 flag 门控 |
| 显式 `SCM_CREDENTIALS` 的保存与交付 | 校验 `uid/gid==0`、`pid==0 或当前任务`（否则 `-EPERM`/`-ESRCH`），然后丢弃不交付 | **改（随批补齐）** | `__scm_send` 校验后 `scm_set_cred` 存 skb；`__scm_recv_common` 交付时 `put_cmsg(SOL_SOCKET, SCM_CREDENTIALS, 12, &ucred)`（pid 用 skb 的，uid/gid=0）。既有的 `lx_scm_t` 已有 `has_cred/cred_pid/cred_uid/cred_gid` 预留字段，直接填 |
| 接收侧自动/显式凭证 cmsg 输出 | 不写凭证 cmsg（`lx_cmsg_write_rights` 只写 `SCM_RIGHTS`） | **改（受限真实现）** | `include/net/scm.h` `__scm_recv_common`：`msg_control == NULL` 且**接收端** `SOCK_PASSCRED`（或带 fd，本层无 secdata）→ `msg_flags |= MSG_CTRUNC` 并丢弃；有 `msg_control` 且**接收端** `SOCK_PASSCRED` 置位 → 先 `put_cmsg(SCM_CREDENTIALS, 12)`（`put_cmsg`：`controllen < 头长` 置 `MSG_CTRUNC` 不写；`controllen < CMSG_LEN(12)` 置 `MSG_CTRUNC` 且按 `controllen` 截断写；够了写完整 12 字节 ucred），再 `scm_detach_fds` 写 `SCM_RIGHTS`——**凭证 cmsg 在 fd cmsg 之前**。接收端未置 `SOCK_PASSCRED` 时**不交付** `SCM_CREDENTIALS`（无论 skb 上有没有凭证，显式的也一样） |
| `recvfrom`/`read` 路径的凭证 | `lx_sp_read` 只回数据 | **不动（边界如实写）** | 内核里 `recvfrom` 也走 `recvmsg`（`msg_control == NULL`）：PASSCRED 置位时内部置 `MSG_CTRUNC` 但用户看不到 `msg_flags`，数据返回值不受影响——与本层现状一致；记录必须被消费（不重复交付） |
| `SO_PASSPIDFD`/`SO_PEERGROUPS`/`SO_PEERSEC` | `-ENOPROTOOPT` | **不做** | T31/T33 已列；没有 pidfd 跨进程凭证与安全模块，硬给假值就是假通过 |
| 命名 socket、AF_INET control、T23/T31/T33 其余边界 | 既有口径 | **不动** | T31/T32/T33 已冻结 |
| 表态表 `s_lx_unsup[]` 25 条 | — | **不动** | T30 已逐条核过 |
| epoll ET/ONESHOT、inotify | — | **不做** | 需引入跨源活动序号/事件源，范围大，另批 |

### 1.2 诚实边界（先说清楚不做什么）

1. **只有 socketpair（匿名 AF_UNIX 对）**；AF_INET 侧的 `SO_PASSCRED`/`SO_PEERCRED` 走 `lx_setsockopt`/`lx_getsockopt` 原逻辑，不变。
2. **单用户单进程槽**：凭证永远是 `{pid = 当前任务号, uid = 0, gid = 0}`；**接收端是否交付 `SCM_CREDENTIALS` 只由接收端自己的 `SO_PASSCRED` 决定**（`__scm_recv_common` 的 `test_bit(SOCK_PASSCRED, &sock->flags)`），发送端单独置位仅让记录带凭证、对接收端不可见；`SO_PEERCRED` 是创建 socketpair 那一刻的任务号（本层 socketpair 由当前任务创建，两端都是它）。没有 `CAP_SYS_ADMIN` 分支、没有多用户 euid/egid 区分。
3. **字节流（SOCK_STREAM）没有 skb 边界**：自动凭证在**每次 `sendmsg`/`write`/`sendto` 成功写入整段数据时**记入该方向管道队首/尾的 SCM 记录（每条写一段配一条记录）；`recvmsg` 读到有记录覆盖的字节时交付对应记录的凭证。跨多条记录的一次读（例如一次读 8 字节覆盖两条各 4 字节的写）只交付**第一条**记录的凭证并消费其记录（镜像本层 T31 对 `SCM_RIGHTS` 的记录锚定规则；Linux 按 skb 边界只取首条 skb 的凭证，并不把多条写者拼接）。DGRAM/SEQPACKET 天然一条报文一条记录，每报文独立凭证。
4. **`SO_PEERCRED` 是创建时快照**：之后当前任务号变化（例如 fork 子进程）不改变已存在 socketpair 的 peercred（Linux 也是 `init_peercred` 一次性记录）。
5. **能力边界**：无 `SO_PASSPIDFD`/`SO_PEERGROUPS`/`SO_PEERSEC`、无安全模块/LSM 标签、无跨进程 fd 传递（沿用 T31 边界）；凭证 cmsg 的 `cmsg_len` 依 ILP32/LP64 两套布局（与 T31 相同 `LX_CMSG_HDR_SIZE`/`LX_CMSG_DATOFF`）。
6. **SCM 队列容量**：每方向管道最多 `LX_SP_SCM_MAX=4` 条记录；满了按 T31 既有语义 `-EAGAIN`（自动凭证也需要一条记录，满时与显式控制消息同样如实返回 `-EAGAIN`，不让数据与控制消息分家）。
7. **`recvmsg` 的 `MSG_PEEK`**：不消费数据也不消费凭证记录（`peek==0` 才 take），与 T31 同。
8. **`recvfrom`/`read` 消耗记录**：置了 PASSCRED 时普通 `recvfrom` 也会消费/丢弃凭证记录（Linux 内部 `MSG_CTRUNC` 但用户不可见），不会把旧凭证挂到后一条消息上；本层 `recvfrom` 函数签名没有 `msg_flags` 输出，不伪造。
9. **`getsockopt` 的 `len` 判序**：先读 `lenp`（坏指针 `-EFAULT`），`len < 0` `-EINVAL`，`len=min(len, 对象大小)`，拷贝 `len` 字节（`copy_to_user` 失败 `-EFAULT`），再写回 `len`（写回失败 `-EFAULT`）；`len==0` 不回写数据、只写回 0。既有 `SO_TYPE`/`SO_DOMAIN`/`SO_ERROR` 分支保持原行为（它们只写 4 字节并总是把 4 写回 `lenp`），避免打破 T23 旧断言；新两个号（PASSCRED/PEERCRED）走新判序。
10. **`setsockopt` 的 `optlen` 判序**：先读 `optlen` 参数（无指针），`optlen < 4` `-EINVAL`；`optval==NULL` 或坏指针 `-EFAULT`；`val != 0` 置位、`val == 0` 清零（Linux `assign_bit` 是赋值不是置位）。不接受的 `level` 仍 `-ENOPROTOOPT`。
11. **T31/T33 其余边界不动**：显式 `SCM_CREDENTIALS` 校验规则不变（`uid/gid != 0` `-EPERM`、`pid` 非当前且越界 `-ESRCH`、其余非自身 `-EPERM`、`cmsg_len != CMSG_LEN(12)` `-EINVAL`）；`SCM_RIGHTS` 队列/引用计数规则不变；`splice` 丢弃凭证记录（Linux `state.msg == NULL` 也丢弃）不变。

12. **接收端置位但记录无凭证**：记录无凭证（发送时两端都没置位、也没有显式 `SCM_CREDENTIALS`，例如只带 `SCM_RIGHTS`）时，接收端置 `SO_PASSCRED` 仍按 `__scm_recv_common` 交付一条全 0 的 `SCM_CREDENTIALS`（`pid=0, uid=0, gid=0`），不置 `MSG_CTRUNC`；`MSG_PEEK` 同样交付且不消费记录与 fd。
13. **fork 档测试口径**：`ARKRTOS_USE_LINUX_FORK=1` 档每任务 id 一张 fd 表，SOCKPAIR 按 `lx_obj_kind()` 归为控制对象不跨 fork 继承（沿用 T12/T23 规则）；`SO_PEERCRED` 的创建快照断言在该档改用「新任务号建对记新任务号」，跨任务号不变的快照语义由单进程槽的其它档覆盖。

### 1.3 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`：常量 `LX_SO_TYPE`/`LX_SO_DOMAIN` ~1023/1109（新加 `LX_SO_PASSCRED 16`、`LX_SO_PEERCRED 17`）；`lx_scm_t` ~1575（已有 `has_cred/cred_pid/cred_uid/cred_gid`）、`lx_pipe_t` ~1589、`lx_sp_t` ~1661（新加每端点 `passcred` 位 + `peer_pid` 等字段）；SCM `lx_scm_drop_front` 4532、`lx_scm_push` 4643、`lx_scm_take` 4679；`lx_socketpair` 4759（创建端点处记 peercred 并清 passcred）；`lx_sp_read` 4988 / `lx_sp_write` 5120；`lx_sp_op_local` 5279（`case 4u` setsockopt、`case 5u` getsockopt）；`lx_cmsg_parse_send` 11221、`lx_cmsg_write_rights` 11310、`lx_sp_sendmsg` ~11348、`lx_sp_recvmsg` ~11404；`lx_sockop` 9808（分发）；`arkrtos_linux_abi_reset`（清 `s_sp`）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t31()` 26125、`t_t32()`、`t_t33()`；主函数 `t_t33(&c);` 之后接 `t_t34(&c);`；SCM 夹具 `sock_run`/`net_reset`/`fresh`/`ck_pending`/`g_block_calls` 与 T31/T33 的 `T31_*`/`T33_*` 数据区；socket 守护 `#if (ARKRTOS_USE_LINUX_SOCKET == 1)`；`LX_MAX_FD=8`。
- 判据文档：`docs/Linux二进制100%兼容-口径与路线图.md` §3 读数、§3.2 网络补充行与 T23/T31/T33 边界行、§4 追加 T34 里程碑行、§7 百分比。

## 2. 判据（起批前冻结，逐条机械可判）

### 2.1 正向判据

1. **宿主用例全绿**：`test_linux_abi_host` 新档 `t_t34()` 内所有断言通过；T23/T31/T33 旧断言原样通过；各档 checks 数只增不减；`SO_PASSCRED`/`SO_PEERCRED` 的 getsockopt/setsockopt 校验在默认档也断言（socketpair 本地语义不依赖 socket 服务），收发凭证路径放在 `#if (ARKRTOS_USE_LINUX_SOCKET == 1)` 守护内（与 `t_t31` 一致）。
2. **setsockopt(SO_PASSCRED) 判序**：`optlen=3` → `-EINVAL`；`optlen=4` 且 `optval` 空指针/越界 → `-EFAULT`；`optlen=4`、值 0 → 返回 0 且 `getsockopt` 读回 0；值 5（非 0 非 1）→ 返回 0 且读回 1；再设 0 → 读回 0；未知 level（如 6）或未知 opt（如 99）→ `-ENOPROTOOPT`。
3. **SO_PASSCRED 按端点隔离**：socketpair 两端 A/B；只对 A 设 PASSCRED → `getsockopt(A)==1`、`getsockopt(B)==0`。
4. **getsockopt(SO_PASSCRED) 判序**：返回 `int` 0/1（4 字节）；`lenp` 指向 0 长度 → 返回 0、数据缓冲不写、`lenp` 写回 0；`lenp` 给 2 → 只写 2 字节、`lenp` 写回 2；`lenp` 给 8 → 写 4 字节、`lenp` 写回 4；`lenp` 值 -1 → `-EINVAL`；`lenp` 或 `optval` 坏指针 → `-EFAULT`。
5. **SO_PEERCRED**：两端都返回 12 字节 `{pid=当前任务号, uid=0, gid=0}`；`lenp` 给 20 → 写 12 字节、`lenp` 写回 12；`lenp` 给 4 → 只写前 4 字节（pid）、`lenp` 写回 4；`lenp` 给 -1 → `-EINVAL`；坏指针 `-EFAULT`。socketpair 创建后任务号不变时重复查读数一致。
6. **自动凭证——接收端置 PASSCRED**：A、B 一对 STREAM；对 B 设 `SO_PASSCRED=1`；A 普通 `send(p[0], "ABC", 3, 0)`；B `recvmsg`（给足 control 缓冲如 64 字节）→ 返回 3、数据 "ABC"、`msg_flags` 无 `MSG_CTRUNC`、control 中第一条 cmsg `level=SOL_SOCKET`、`type=SCM_CREDENTIALS`、`cmsg_len=CMSG_LEN(12)`、ucred=`{当前 task,0,0}`。
7. **发送端单独置 PASSCRED 不交付**：对 A 设 `SO_PASSCRED=1`（B 未设）；A `send` 3 字节；B `recvmsg`（带 control 缓冲）→ 返回 3、**没有** `SCM_CREDENTIALS` cmsg、`msg_flags` 无 `MSG_CTRUNC`（镜像 `__scm_recv_common` 只看接收端 flag）；随后对 B 也设 `SO_PASSCRED=1`，A 再 `send` 3 字节，B `recvmsg` → 返回 3 且收到 `SCM_CREDENTIALS{当前 task,0,0}`（任一端置位时发送侧 `maybe_add_creds` 都已让记录带凭证）。
8. **未置位则无凭证**：两端都不设 PASSCRED；A `send` 3 字节；B `recvmsg` 返回 3、无 cmsg、control 未被写、`msg_flags` 无 `MSG_CTRUNC`。
9. **显式 SCM_CREDENTIALS**：A `sendmsg` 带显式 `SCM_CREDENTIALS{pid=0,uid=0,gid=0}`、两端都未置 PASSCRED；B `recvmsg`（带 control 缓冲）→ 返回数据、**没有** cmsg（接收端未置位不交付）；给 B 设 `SO_PASSCRED=1` 后 A 再显式发一条（`pid=当前任务` 或 `pid=0`）→ B `recvmsg` 收到 `SCM_CREDENTIALS`，pid 为当前任务号、uid/gid=0；显式 `uid=1` 仍 `-EPERM`、`cmsg_len` 错仍 `-EINVAL`（T31 规则不破）。
10. **control 缓冲不足 / NULL**：B 设 PASSCRED，A `send` 3 字节；B 用 `recvmsg` 且 control 缓冲只有 8 字节（< `CMSG_HDR_SIZE`，`put_cmsg` 第一道）→ 返回 3、`msg_flags` 含 `MSG_CTRUNC`、control 里没有完整 cmsg；`control=NULL, controllen=0` → 返回 3、`msg_flags` 含 `MSG_CTRUNC`；B 未设 PASSCRED 时同样 `control=NULL` 但消息无 fd → 返回 3、**无** `MSG_CTRUNC`。
11. **凭证与 SCM_RIGHTS 顺序**：B 设 `SO_PASSCRED=1`，A 建管道 `(pr,pw)` 并 `sendmsg(p[0], 4B + SCM_RIGHTS(pr))`，然后关 `pr`；B `recvmsg`（control 缓冲 128 字节）→ 返回 4、新 fd 已装好且可读回与 `pw` 写入一致的字节；control 中**第一条** cmsg 是 `SCM_CREDENTIALS`（pid 当前任务/0/0），**第二条**是 `SCM_RIGHTS`（含新 fd）；`msg_flags` 无 `MSG_CTRUNC`；两条 cmsg 对齐步长按 ILP32/LP64。
12. **DGRAM / SEQPACKET 每报文凭证**：DGRAM 对，B 设 PASSCRED；A 先 `send` "oo" 再 `send` "pp"（两次独立 sendmsg 路径）；B 两次 `recvmsg` 各收到 2 字节与各自的 `SCM_CREDENTIALS`（第一次消费记录后第二次仍有新记录）；SEQPACKET 同样成立（且 `MSG_TRUNC`/整条语义不破）。
13. **PEEK 不消费**：B 设 PASSCRED，A send "xy"；B `recvmsg(MSG_PEEK)` → 返回 2 且带凭证 cmsg；再 `recvmsg` → 仍返回 2 且仍带凭证 cmsg；再 `recvmsg(MSG_DONTWAIT)` → `-EAGAIN`。
14. **recvfrom 消耗凭证记录**：B 设 PASSCRED，A send "zz"；B `recvfrom` 读走 2 字节（返回 2）；之后 A 再 send "ww" 且 B 关掉 PASSCRED 再 `recvmsg` → 返回 2 且无 cmsg（旧记录不串到新消息）。
15. **覆盖率**：`coverage_gate.py` 的 `arkrtos_linux_abi` 并集 **≥ 97.60（基线只许上提，禁止 `--update`）**。
16. **子门禁**：`linux_abi_gate` 14 passed；`warn_gate` 零告警；全量 `ci_gate --jobs 1` **142 passed / 1 failed(api-doc 用户 WIP 如实留红) / 0 skipped**；`icount-stack` 判据行读数不劣化、`-icount` 档零 FATAL。

### 2.2 反假绿（坏样本必须被判红）

1. `setsockopt(SO_PASSCRED)` 忽略 `optlen` 直接读 4 字节：判据 2 的 `optlen=3` 得 0 而不是 `-EINVAL`，红。
2. 把 `SO_PASSCRED` 记成整对共享一个位而不是按端点：判据 3 红。
3. `getsockopt(SO_PASSCRED)`/`SO_PEERCRED` 不按 Linux `len` 判序（例如不管 `lenp` 值总写 4/12 字节）：判据 4/5 的 `lenp=2`/`lenp=4`/`lenp=-1` 红。
4. 接收侧交付凭证 cmsg 不看接收端 flag（只看记录有没有凭证）：判据 7 前半（B 未置位却收到 cmsg）红；接收侧不看记录凭证、凭接收端 flag 临时编一个：判据 9（显式凭证 / 未设 PASSCRED 的 B）红。
5. 不设 PASSCRED 也自动塞凭证：判据 8 红。
6. 显式 `SCM_CREDENTIALS` 仍只校验不保存/不交付：判据 9 后半（B 置位后收不到）红。
7. control 不够或 NULL 仍正常无 `MSG_CTRUNC`：判据 10 红。
8. 先写 `SCM_RIGHTS` 再写 `SCM_CREDENTIALS`（顺序反）：判据 11 红。
9. PEEK 把凭证记录消费掉或第二次读不到：判据 13 红。
10. `recvfrom` 不消费凭证记录，后续 recvmsg 串出旧凭证：判据 14 红。
11. 改完 `coverage_gate` 掉到 97.60 以下：必须红（不许 `--update`）。

## 3. 实现要点（判序照内核，边界照 §1.2）

- **数据结构**：`lx_sp_t` 加 `uint8 passcred;`（用 `lx_sp_epbit(ep)` 位记端点 A/B）+ `int32 peer_pid;`（创建时的 `arkrtos_current_task_id`）；`lx_socketpair` 初始化处清零 `passcred` 并记 `peer_pid`（失败回滚路径一并清）。`arkrtos_linux_abi_reset` 清 `s_sp` 时一并清这些字段（若逐字段清）。
- **常量**：加 `LX_SO_PASSCRED (16)`、`LX_SO_PEERCRED (17)`（放 `LX_SO_DOMAIN` 附近，注意 `#ifndef` 块与外层块两处，依文件现有风格）。
- **setsockopt（`lx_sp_op_local` case 4u）**：从 `p_ctx` 取 `level`(arg1)、`opt`(arg2)、`optval`(arg3)、`optlen`(arg4)；`level != SOL_SOCKET` 或 `opt != SO_PASSCRED` → `-ENOPROTOOPT`；`optlen < 4` → `-EINVAL`；`optval==NULL` 或 `copy_from_user(&v,optval,4)` 失败 → `-EFAULT`；`v != 0` 置位、否则清位（`s_sp[sp].passcred |= epbit` / `&= ~epbit`）；返回 0。
- **getsockopt（case 5u）**：`level != SOL_SOCKET` 或未知 opt → `-ENOPROTOOPT`；先 `copy_from_user(&len, lenp, 4)` 失败 `-EFAULT`；`len < 0` `-EINVAL`；`SO_PASSCRED`：`n = min(len, 4)`、`v = !!test_bit`，`n>0` 时 `copy_to_user(val,&v,n)` 失败 `-EFAULT`，然后 `copy_to_user(lenp,&n,4)` 失败 `-EFAULT`；`SO_PEERCRED`：`ucred[3] = {peer_pid, 0, 0}`，`n = min(len, 12)`，拷贝 `n` 字节失败 `-EFAULT`，写回 `n`。保留 `SO_TYPE`/`SO_DOMAIN`/`SO_ERROR` 现有分支原样。
- **发送侧**：`lx_cmsg_parse_send` 增加输出参数（例如 `int32 *p_has_cred, int32 *p_cpid, int32 *p_cuid, int32 *p_cgid`）或在成功时写入调用方传入的小结构；显式 `SCM_CREDENTIALS` 校验通过后把 `pid`（若为 0 归一成当前任务号）/0/0 存下；校验失败路径保持原 errno。`lx_sp_sendmsg` 在 `lx_sp_write` 成功且 `rc == total` 后：若显式凭证有则用它，否则若 `s_sp[sp].passcred` 或对端 passcred（发送端或接收端任一）置位则填 `{当前 task, 0, 0}`；有凭证（或 nfd>0）时需要一条 SCM 记录——`lx_scm_push` 扩成可带凭证（或新增 `lx_scm_push_cred` / 扩签名调用点全改）；记录满仍 `-EAGAIN` 且把已写数据留管道（T31 既有语义，注明边界）？——注意 T31 现状是写数据后才 push，push 失败返回错误但数据已写入；本批保持一致并如实写边界，不新造假行为。若既无 nfd 也无凭证，不建记录。**普通写路径**（`lx_sp_write` 被 `write`/`sendto` 调用）+ 任一端 passcred 时也要自动凭证：在 `lx_sp_write` 成功写完 `want` 字节后调用统一助手 `lx_sp_maybe_cred(wpi, sp, ep, nbytes)` 建一条无 fd 带凭证的记录（内部调 `lx_scm_push` 扩签名）；`lx_sp_sendmsg` 也走同一助手避免两套。注意 `lx_sp_write` 被多段阻塞重放调用：只有整段写完（返回 `want`）时记一条凭证记录，与 Linux 一条 sendmsg 一条 skb 对齐；分段的边界在 §1.2 第 3 条写清。
- **接收侧**：`lx_sp_recvmsg` 在 `res > 0` 且 `peek==0` 时，从 `lx_scm_take` 同时取回 `has_cred/cred_pid/cred_uid/cred_gid`（扩 `lx_scm_take` 输出参数或在管道首记录取凭证；注意 T33 的 `lx_scm_splice_consume` 不交付凭证，保持丢弃）；发送时由 `unix_passcred_enabled`（发送端或接收端任一端 passcred，或对端已无读者）决定是否把凭证写进记录；接收时只在**接收端自身** `passcred` 置位时交付记录里存的凭证（`__scm_recv_common` 的 `test_bit(SOCK_PASSCRED, &sock->flags)`；接收端后来才设位也不会凭空产生凭证——新发一条才有）。接收端 `passcred` 置位时：`control==NULL` 或 `controllen < LX_CMSG_HDR_SIZE` → `ctrunc=1` 不写；`controllen < LX_CMSG_LEN(12)` → `ctrunc=1` 且按 `controllen` 截断写（`cmsg_len = controllen`，数据写 `controllen - LX_CMSG_DATOFF` 字节）；够写完整 `SCM_CREDENTIALS`；随后 `SCM_RIGHTS` 接在 `LX_CMSG_SPACE(12)` 之后，按剩余 `controllen` 判断是否装得下（装不下置 `MSG_CTRUNC`，不装多余 fd）。`control==NULL` 时即使接收端未置 passcred，只要记录带 fd 也置 `MSG_CTRUNC`（镜像 `scm->fp` 条件）。若 `peek==1` 且记录有凭证，也按记录当前状态交付凭证（不消费记录）。为让 PEEK 能拿到凭证，`lx_scm_take` 的 peek 路径改为只读不消费（或在 recvmsg 里 peek 时单独读队首 record 的凭证）。
- **C 语言口径**：内核无 `uint64` typedef，用 `unsigned long long`/`long long`；`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 是 CRLF-pure，改文件必须二进制读写并校验 `b.count(b'\n')==b.count(b'\r\n')`。
- **测试数据区**：`t_t34()` 的偏移避开 `T31_*`（0x20000 段）与既有 `T_*_OFF`；socketpair 夹具复用 T23/T31/T33 现有写法；`LX_MAX_FD=8` 注意关掉不再用的 fd。

## 4. 交付物与门禁

| 交付物 | 内容 |
|--------|------|
| 内核 | `kernelsrc/src/arkrtos_linux_abi.c`：`SO_PASSCRED`/`SO_PEERCRED` 常量与 setsockopt/getsockopt 判序、`lx_sp_t` passcred/peercred、发送侧自动凭证（任一端置位、显式优先）、接收侧 `SCM_CREDENTIALS` cmsg（在 `SCM_RIGHTS` 之前、`MSG_CTRUNC`、PEEK 不消费） |
| 用例 | `kernelsrc/tests/test_linux_abi_host.c`：`t_t34()`（§2.1 第 2–14 条逐条断言），T23/T31/T33 旧断言不改 |
| 文档 | 本文；`口径与路线图.md` §3/§3.2/§4/§7；`docs/README.md` 与 `docs/README.en.md` 索引 |
| 门禁 | 宿主各档（default/socket/64 档）+ `linux_abi_gate` + `coverage_gate`（禁 `--update`）+ `warn_gate` + 全量 `ci_gate --jobs 1` + `icount-stack` |

## 5. 本批不做（保持表态，理由在 §1.1）

`SO_PASSPIDFD`/`SO_PEERGROUPS`/`SO_PEERSEC`、`SO_*` 其余选项（`SO_REUSEADDR`/`SO_SNDBUF` 等仍 `-ENOPROTOOPT`）、AF_INET 侧 `SO_PASSCRED`/`SO_PEERCRED` 与 control 消息、命名 AF_UNIX socket、跨进程 fd/cred 传递与多用户 euid/egid、安全模块/LSM 标签、epoll ET/ONESHOT、inotify 事件源、表态表 25 条（T30 已核）、T8/T23/T31/T33 其余既有边界。
