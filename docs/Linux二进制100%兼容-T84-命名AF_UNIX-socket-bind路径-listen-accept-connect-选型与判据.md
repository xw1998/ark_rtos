# T84：命名 AF_UNIX socket（bind 路径 / listen / accept / connect，选型与判据，起批前冻结）

日期：2026-12-19　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按路线图 §3.2，把 AF_UNIX socket 从「只有匿名 socketpair」扩展到**命名 socket**：`socket(AF_UNIX, STREAM/DGRAM/SEQPACKET/RAW)`、`bind` 到 sockaddr_un 路径名或抽象名（含 alen=2 自动抽象名）、`listen`、`accept4`、`connect`、`getsockname`/`getpeername` 地址写回与截断、DGRAM sendto/recvfrom 按名字路由与来源地址、`unlinkat` 解绑路径名。连接后的 STREAM/SEQPACKET 与绑定后的 DGRAM 复用既有 `LX_FD_SOCKPAIR` + `s_sp` 端点对象，因此 read/write/readv/writev/sendmsg/recvmsg/SCM_RIGHTS/poll/select/epoll/AIO/io_uring 读写的既有语义直接生效。语义依据 WSL2 Ubuntu 24.04（6.18.58.1-microsoft-standard-WSL2）探针实测；AF_INET 路径不动。

## 1. 选型

### 1.1 逐条选型依据（WSL 6.18 探针实测）

- **socket(AF_UNIX, type, proto)**：先掩掉 NONBLOCK(0x800)/CLOEXEC(0x80000)；STREAM=1/DGRAM=2/SEQPACKET=5/RAW=3 创建成功；type=4/0 → `-ESOCKTNOSUPPORT(94)`；type>=15 → `-EINVAL(22)`；proto=0 或 1(PF_UNIX) 成功，proto=6 → `-EPROTONOSUPPORT(93)`；NONBLOCK|CLOEXEC 组合接受。
- **bind**：alen=0/1 → `-EINVAL(22)`；alen=2 且 family=AF_UNIX → 0，Linux 自动绑定抽象名，getsockname 返回 alen=8、data=family + `\x00` + 5 字节名（leading NUL 抽象名）；alen=3/4 且路径全零 → `-EINVAL`；普通路径 bind 成功，getsockname alen = 2 + pathlen + 1（含结尾 NUL），data=family+path+`\x00`；抽象名 family+`\x00t84abs` bind 成功，getsockname alen=2+抽象载荷（含前导 NUL、无额外 NUL）；同路径另一 fd bind → `-EADDRINUSE(98)`；同 fd 再 bind → `-EINVAL(22)`；family!=AF_UNIX 带路径 → `-EINVAL(22)`；路径长度相对/绝对 107 成功、108 → `-EINVAL(22)`；带结尾 NUL 且 alen=2+len+1 成功；重复抽象名 → `-EADDRINUSE(98)`。
- **监听 fd 生命周期**：监听 fd close 后路径仍在：connect → `-ECONNREFUSED(111)`、rebind → `-EADDRINUSE(98)`、unlink 后 rebind → 0；监听 fd 开着但 unlink 路径后可 rebind 同路径成功。
- **listen**：已 bind STREAM backlog=4/0/-1 均 0（负值当 0、上界裁剪）；未 bind STREAM → `-EINVAL(22)`；DGRAM/RAW → `-ENOTSUP(95)`。
- **accept4**：监听 fd 自身非阻塞（O_NONBLOCK）才使无 pending 时返回 `-EAGAIN(11)`；`SOCK_NONBLOCK` flag 只作用于新 fd；flags 非法位 0x10000 → `-EINVAL(22)`；CLOEXEC 对新 fd 生效；accepted fd getsockname=监听路径、getpeername=对端地址（未绑定客户端 alen=2，仅 family）；已连接后 `connect` 同 fd → `-EISCONN(106)`；客户端未 bind getsockname alen=2/data=`\x01\x00`，getpeername=监听路径；双向 read/write 成功；SEQPACKET 报文边界不粘连。
- **connect 错误**：不存在路径 → `-ENOENT(2)`；普通文件/目录/已 bind 未 listen → `-ECONNREFUSED(111)`；family!=AF_UNIX → `-EINVAL(22)`；alen=2 空地址 → `-EINVAL(22)`；类型不匹配 → `-EPROTOTYPE(91)`。
- **DGRAM**：已 bind DGRAM connect 到已 bind DGRAM → 0；connect 后客户端 getsockname alen=2、getpeername 返回目标路径；客户端 write/服务端 read 成功；服务端未 connect 直接 write 回 → `-ENOTCONN(107)`；未绑定 DGRAM sendto 不存在路径 → `-ENOENT(2)`。
- **RAW**：`socket(AF_UNIX, SOCK_RAW, 0)` 创建成功；bind 成功；listen → 95；connect(self path) 成功。
- **getsockname 截断**：alen 回写真实长度；alen=1 也返回 0；getpeername 未连接 → `-ENOTCONN(107)`。

### 1.2 诚实边界

1. **内存平坦命名空间**：命名 socket 只存在 `s_unx` 对象池里，不落盘、不创建 VFS inode、不查 VFS 已有普通文件/目录冲突（因此 bind 到已存在普通文件或不存在父目录不会像 WSL 那样返回 `-EADDRINUSE`/`-ENOENT`，而是成功）；`unlinkat` 成功路径按传入路径字符串精确匹配解除 pathname 绑定，抽象名不可 unlink；`arkrtos_linux_abi_reset` 清空整池。
2. **地址长度上限**：pathname 名 107 字节（WSL 同）；超过 `-EINVAL`；抽象名载荷上限 107 字节；sockaddr_un 长度上限 110 字节。`LX_PATH_MAX=64` 是 fd.path 用的，命名 socket 地址另用 108 字节地址结构。
3. **容量**：命名对象池 `LX_UNX_MAX=8`（绑第 9 个不同名字 → `-ENFILE(23)`）；监听 pending 队列与连接端点沿用 `LX_SP_MAX=4`，端点池耗尽如实 `-ENFILE`（connect/accept 可能返回）；DGRAM 每个 socket 占一对端点，同受 4 个端点对象约束。
4. **DGRAM 报文上限**：单报文仍受 `LX_PIPE_BUF=256`（超限 `-EMSGSIZE`）、队列 `LX_SP_DG_MAX=4`；来源地址记在接收队列的槽里，MSG_PEEK 不消费来源地址与报文。
5. **阻塞模型沿用 `LX_RET_RETRY` 重放**：阻塞 accept（pending 空）/阻塞 connect（pending 满）/阻塞 DGRAM sendto（队列满）经重放整条重试；不可重放端口如实 `-EAGAIN`，不假装阻塞成功。accept 自身是否非阻塞只看监听 fd 的 O_NONBLOCK，不看 accept4 flags（WSL 同）。
6. **SOCK_RAW 最小面**：只支持创建、bind、getsockname、connect 到同名同类型对象返回 0；listen → `-ENOTSUP`；不做 RAW 数据通路（read/write 返回 `-ENOTCONN`）。
7. **io_uring BIND(56)/LISTEN(57)/ACCEPT/CONNECT 仍只认 AF_INET `LX_FD_SOCKET`**；连接后的 AF_UNIX 是 `LX_FD_SOCKPAIR`，io_uring READ/WRITE/READV/WRITEV/SENDMSG/RECVMSG/SHUTDOWN/POLL 等按既有 SOCKPAIR 语义自动生效。
8. **不跨 fork 继承**：命名 socket（`LX_FD_UNIX`）与 AF_UNIX 的 SOCKPAIR 端点都在 `lx_obj_kind` 对象类口径内，fork 子进程得到空槽；dup 共享对象（`LX_FD_UNIX` 记对象引用，SOCKPAIR 按端点计数）。
9. **端点模型**：STREAM/SEQPACKET connect 成功把客户端 fd 原地转成 `LX_FD_SOCKPAIR(ep=0)`，accept4 生成 `LX_FD_SOCKPAIR(ep=1)`，两端共用同一 `s_sp`；失败不改 fd/对象。DGRAM 在 `socket()` 时分配邮箱端点对，fd 持 ep=0，对象隐式持 ep=1（最后一枚 ep=0 fd 关闭时一并归还）。
10. **addr 写回**：`getsockname`/`getpeername` 写 `min(alen, 真实长度)` 字节并向 `*lenp` 回写真实长度，返回 0；addr 或 lenp 为 NULL → `-EFAULT`；`getpeername` 未连接 → `-ENOTCONN`；SO_DOMAIN 对 AF_UNIX 返回 AF_UNIX。
11. **命名 DGRAM 的选项与 shutdown**：SO_TYPE/SO_DOMAIN/SO_ERROR/SO_PASSCRED/SO_PEERCRED 与既有 socketpair 口径一致；unconnected STREAM 的 read/write/sendto/recvfrom/shutdown 返回 `-ENOTCONN`，select/epoll 不就绪。

## 2. 判据（正向 + 反假绿）

1. **socket(AF_UNIX)**：STREAM/DGRAM/SEQPACKET/RAW 创建成功返回 fd>=3；type=4/0 → `-ESOCKTNOSUPPORT(94)`；type=15 → `-EINVAL`；proto=1 成功、proto=6 → `-EPROTONOSUPPORT(93)`；NONBLOCK|CLOEXEC 接受且 F_GETFL 带 O_NONBLOCK / F_GETFD 带 FD_CLOEXEC；AF_INET 旧路径与其它域 `-EAFNOSUPPORT` 不回归。
2. **bind 判序与名字**：alen=0/1 → `-EINVAL`；family!=AF_UNIX → `-EINVAL`；路径全零 / alen=2 之外的空名 → `-EINVAL`；普通路径 bind 成功且 getsockname 返回 family+path+`\x00`、alen=2+len+1；抽象名 bind 成功且 getsockname 返回 family+`\x00`+name、alen=2+1+len；alen=2 自动抽象名 getsockname alen=8；同 fd 再 bind → `-EINVAL`；同路径/同抽象名另一 fd bind → `-EADDRINUSE(98)`；路径 107 成功、108 → `-EINVAL`。
3. **listen**：未 bind STREAM → `-EINVAL`；已 bind STREAM/SEQPACKET backlog=0/-1/4 返回 0（负值/上界裁剪）；DGRAM、RAW → `-ENOTSUP(95)`；重复 listen 允许。
4. **STREAM connect/accept 数据通路**：不存在的名字 connect → `-ENOENT`；已 bind 未 listen → `-ECONNREFUSED`；类型不匹配 → `-EPROTOTYPE(91)`；成功后客户端 fd 变 SOCKPAIR、双向 write/read 字节一致；accept4 返回 fd 与客户端互通；accepted fd getsockname=监听路径、getpeername=客户端地址（未 bind 客户端 alen=2）；客户端 getsockname alen=2、getpeername=监听路径；已连接再 connect → `-EISCONN`。
5. **accept4 flags 与阻塞**：flags 非法位 → `-EINVAL(22)`（不消耗 pending）；SOCK_NONBLOCK/CLOEXEC 只作用于新 fd；监听 fd 非阻塞且 pending 空 → `-EAGAIN(11)`；阻塞监听 fd pending 空在 `g_restart_rc=0` 下登记重放（`LX_RET_RETRY`，不写 a0、sleep 次数 1），之后 connect 入队再调用可成功 accept（pending 被消耗、对象状态变化）。
6. **SEQPACKET**：connect/accept 后两次 write 两条报文，对端两次 read 各得一条不粘连（报文边界保持）；accept/getpeername 字节一致。
7. **监听 fd 生命周期与 unlink**：监听 fd close 后 connect → `-ECONNREFUSED`、rebind → `-EADDRINUSE`；`unlinkat(path)` 成功后同路径 rebind 成功；监听 fd 开着 unlink 后 rebind 成功；unlink 不存在的名字不影响其它绑定；抽象名 bind 后 getsockname 字节自检。
8. **DGRAM 路由与来源地址**：bind 两个 DGRAM；sendto 到不存在名字 → `-ENOENT`；未 connect 写/`sendto(addr=0)` → `-ENOTCONN(107)`；sendto 到已 bind 目标 → 目标 recvfrom 收到字节且来源地址=发送方（已 bind 则 family+path+NUL，未 bind 则 alen=2）；MSG_PEEK 不消费报文与来源地址；connect 到不存在名字 → `-ENOENT`、到 STREAM 目标 → `-EPROTOTYPE`；connect 成功后客户端 getsockname alen=2、getpeername=目标路径；客户端 write → 目标 read 收到；目标 sendto 回客户端绑定名 → 客户端 read 收到；目标未 connect 直接 write 回 → `-ENOTCONN`；目标关闭后 sendto → `-ECONNREFUSED`；单报文 >256 → `-EMSGSIZE`；满队列非阻塞 sendto → `-EAGAIN`。
9. **地址写回与截断**：getsockname alen=1 → 返回 0 且 `*lenp` 回写真实长度；alen=4 只写 4 字节；addr=0 或 lenp=0 → `-EFAULT`；getpeername 未连接 → `-ENOTCONN`；SO_DOMAIN=AF_UNIX、SO_TYPE 正确；未连接 STREAM 的 read/write/sendto/recvfrom/shutdown → `-ENOTCONN`，select 不就绪。
10. **dup / close 引用**：dup 未连接 STREAM fd 后 close 原 fd，dup 副本仍可用 getsockname 并 listen；dup 已连接 SOCKPAIR 端点后 close 原 fd，对端写仍不 EPIPE，副本关闭后对端读 EOF/写 EPIPE（既有端点计数语义）；DGRAM fd close 后其绑定名仍占（rebind → `-EADDRINUSE`，sendto → `-ECONNREFUSED`）。
11. **容量**：第 9 个不同名字 bind → `-ENFILE(23)`；4 个连接端点占满后第 5 个 connect/accept → `-ENFILE`；释放后（unlink/close）可再建。
12. **RAW 最小面**：RAW bind 成功、listen → `-ENOTSUP`、getsockname 正确、connect 同名同类型 → 0。
13. **反假绿**：每个成功用例同时断言对象侧状态（fd kind/pipe、sp 端点、队列字节、名字占用、pending 消耗、引用计数）；负例断言失败后名字/队列/fd/端点未被改动；不伪造返回值，不可重放端口如实回 `-EAGAIN`。
14. **不造假与最小改动 / 构建门禁 / 文档**：只改 `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` 与文档；不动 `tools/coverage_gate.py` 与基线、禁 `--update`；不碰 17 个用户 WIP；八档宿主 0 failed、0 告警；三门禁 + 13 档覆盖率并集 + 全量 `ci_gate.py --jobs 8 --timeout 2400` 在 T84–T85 全部功能完成后统一跑；判据文档（CRLF）+ README（LF）+ 路线图/已知限制/§4 回填；逐文件 `git add`、一次提交推送 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：新增 `LX_FD_UNIX(23)`、`LX_UNX_MAX=8`、`LX_UNX_ADDR_MAX=108`、`lx_unx_t`（`used/refs/bound/listening/closed/abs/namelen/stype/sp/has_peer` + 名字/对端名）、`s_unx[]`；`lx_sp_t` 增每端点本地/对端地址元数据与 DGRAM `unx` 关联，`lx_pipe_t` 增每报文来源地址环；`lx_sock_validate`/`lx_socket` 按 AF_UNIX 分派；`lx_bind`/`lx_listen`/`lx_accept`/`lx_connect` AF_UNIX 分支；`lx_unx_*` 命名空间查找/路由/地址写回/绑定/解绑/关闭助手；`lx_sp_addr_out`/`lx_sp_op_local`/`lx_sp_write_f`/`lx_sp_sendmsg_f`/`lx_sp_recvmsg_f` 接入地址元数据与 DGRAM 路由；`lx_sockop` 接入 `LX_FD_UNIX`；`lx_obj_kind/inc/dec`、`lx_fd_clone_fromp`、`lx_fd_release`、`lx_proc_zero`、`lx_read_body`/`lx_write_body`、select/epoll 就绪、`lx_unlinkat_core`、`arkrtos_linux_abi_reset` 同步；新增 `LX_EADDRINUSE`。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t84` 及子函数（`#if (ARKRTOS_USE_LINUX_SOCKET == 1)` 守卫，`main` 在 `t_t83(&c);` 后接线 `t_t84(&c);`），覆盖 §2 判据 1–12。
- 路线图 `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`、本判据文档 §4 回填。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现与测试落地

- 生产（`kernelsrc/src/arkrtos_linux_abi.c`）：新增 `LX_FD_UNIX(23)`、命名对象池 `s_unx[LX_UNX_MAX=8]` 与序号 `s_unx_seq`、`lx_unx_*` 命名 socket 创建/bind/listen/accept/connect/地址写回/解绑/关闭清理助手；STREAM/SEQPACKET connect 成功把客户端 fd 原地转 `LX_FD_SOCKPAIR(ep=0)`、accept4 生成 `LX_FD_SOCKPAIR(ep=1)`，DGRAM 在 `socket()` 时分配端点对；`lx_sp_t` 增每端点 `loc`/`peer` 地址元数据、`lx_pipe_t` 增每报文 `dg_src` 来源地址环；`lx_sp_op_local`/`lx_sockop` 分派 `LX_FD_UNIX` 与命名 SOCKPAIR 的 getsockname/getpeername/sendto/recvfrom/setsockopt/getsockopt/shutdown；`lx_unlinkat_core` 接入 `lx_unx_unbind_path` 摘名；`lx_obj_kind`/`lx_obj_inc`/`lx_obj_dec`、`lx_fd_release`、dup、`arkrtos_linux_abi_reset` 同步。
- 测试（`kernelsrc/tests/test_linux_abi_host.c`）：新增 `t_t84` 及子函数（`t84_a_create`/`t84_b_bind`/`t84_c_listen`/`t84_d_stream`/`t84_e_block`/`t84_f_seqpacket`/`t84_g_life`/`t84_h_dgram`/`t84_i_opts`/`t84_j_dup`/`t84_k_cap`/`t84_l_raw`），`#if (ARKRTOS_USE_LINUX_SOCKET == 1)` 守卫，`main` 在 `t_t83(&c);` 后接线 `t_t84(&c);`；§2 判据 1–12 逐条落断言，补测覆盖创建/地址错误面、阻塞 accept 与阻塞 connect 重放（pending 满 4）、pending/端点/命名槽/EMFILE 容量边界、监听生命周期与摘名、DGRAM 路由与来源地址、选项与截断、dup 共享、RAW 最小面与匿名 socketpair 拒绝面。
- 宿主结果（0 failed、0 告警）：default **12502** / socket **20071** / 64 **19513** checks；其余五档与三门禁、13 档并集、全量 `ci_gate.py` 按用户指示留 T84–T85 全部功能完成后统一跑。
- 补测（同批 T85 统一补齐，`t84_m_extra`）：覆盖 M1（DGRAM sendto STREAM 目标 `-EPROTOTYPE`、坏用户缓冲 `-EFAULT`、getsockopt 坏 `optval`/`optlen` `-EFAULT`、未监听 STREAM accept `-EINVAL`）、M2（DGRAM 关闭后 `-ECONNREFUSED`）、M3（pending 队列 4 满后非阻塞 connect `-EAGAIN`）、M4（msg_name 发送/来源地址回写、已连接 sendmsg、未连接无 name `-ENOTCONN`、非空 control `-EOPNOTSUPP`、坏 msg_name/iovec 表/基址 `-EFAULT`、满队列 `T_MSG_DONTWAIT` `-EAGAIN`、阻塞满队列 `ck_pending`、挂起信号 `-EINTR` 且不睡眠）；宿主 socket 系档位由此增 843 checks（socket 20142 / 64 19584 / combo 20597 / sigio_socket 20330 / sigio_64 19772，0 failed）。
- 订正：`unlinkat` 路径缓冲 `LX_PATH_MAX=64`，带前导 `/` 的 63 字符路径为上限、64 字符起 `-ENAMETOOLONG`；因此 `lx_unx_unbind_path` 的 `len > 107` 分支经 unlinkat 不可达（路径已被拷贝层拒绝），列入结构性不可达候选。

### 4.2 结构性不可达（统一覆盖率重跑已核对）

- 统一覆盖率重跑（T85 批）后 T84 新增代码剩余未覆盖 **16 行**，逐行证据见 [Linux二进制100%兼容-T85-process_vm_readv-writev跨进程-选型与判据](Linux二进制100%兼容-T85-process_vm_readv-writev跨进程-选型与判据.md) §4.3：`lx_unx_sa_in` 自动命名循环花括号记账行（6776）、`lx_unx_dgram_send` sp 无效防御（6903–6904）与目标读管道防御（6928–6929）、`lx_unx_fd_op` switch default（7044–7045/7047）、`lx_sp_read_f` 读管道守卫（7104–7105）、`lx_unx_socket_create`/`lx_unx_accept` 的 `lx_fd_bind_ofd` 失败 `-ENFILE`（12022/12214）、`lx_unx_bind`/`lx_unx_listen`/`lx_unx_connect` 末尾 `-ENOTSOCK`（12136/12167/12356）。
- 订正：`lx_unx_unbind_path` 的 `len==0 || len>107` 与 `lx_sa_out_payload` 的 `lenp` 回写失败分支经统一重跑已由既有用例/新用例覆盖（不在未覆盖清单），此前候选撤销。
- 测试可达分支已在 T85 统一批次补齐（`t84_m_extra`），覆盖率与门禁读数见 T85 判据 §4.2。
## 5. 后续订正（T94）

T94（2026-12-20，判据文档 `Linux二进制100%兼容-T94-§3.2剩余语义欠账收口VII-选型与判据.md`）对本文的订正，不改上方冻结判据数值：

- §1.2 第 11 条：未绑定/未连接/监听命名 `AF_UNIX` fd（`lx_unx_fd_op`）自 T94 起补齐完整 `SOL_SOCKET` 选项面（默认 `SNDBUF`/`RCVBUF`=212992、`RCVLOWAT`/`SNDLOWAT`=1、`LINGER`/`TIMEO`，读写归一与判序，选项存 OFD 使 dup/SCM 共享并随 `connect` 迁移、`SO_ACCEPTCONN` 随 `listen` 变 1），不再只认 `SO_PASSCRED` 与 `SO_TYPE`/`SO_DOMAIN`/`SO_ERROR`；未连接 fd 的 `SO_PEER*` 仍 `-ENOPROTOOPT`。
- 非法 `level`（`level != SOL_SOCKET`）自 T94 起在命名 `AF_UNIX` fd 上按 WSL2 6.18 实测返回 `-EOPNOTSUPP(95)`（原为 `-ENOPROTOOPT`）；`t84_i_opts` 4 处旧断言已同步订正。
