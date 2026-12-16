# T69：io_uring 同步 opcode 扩展：BIND(56)/LISTEN(57)（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T68 后本层 io_uring 已有 46 个 opcode（SELECT+SOCKET）/ 37 位（仅 SELECT）/ 43 位（仅 SOCKET）/ 34 位（都无），
socket 同步族已覆盖 SOCKET(45)/ACCEPT(13)/CONNECT(16)/SEND(26)/RECV(27)/SENDMSG(9)/RECVMSG(10)/SEND_ZC(47)/SENDMSG_ZC(48)，
但 Linux 6.18 新增的 `BIND(56)`/`LISTEN(57)` 仍落 `res=-EINVAL`（probe 位为 0）。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t69_probe.c`～`t69_probe3.c` 实测补齐
`BIND(56)`/`LISTEN(57)` 的受限真实现：复用本层 `ARKRTOS_NET_SUB_BIND`/`ARKRTOS_NET_SUB_LISTEN` 原语与
`lx_uring_pick_file` 固定文件表，仅 SOCKET 档编入，并如实写明边界。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`IORING_REGISTER_PROBE`：
`last_op=62 ops_len=63`，op0..62 supported 位全=1，旧用户态 `/usr/include/linux/io_uring.h` 只到 54）：

| 用例 | WSL 6.18 实测 | 本层现状（T68） | 本批判定 |
|------|---------------|------------------|---------|
| 候选取舍 | 残余 opcode：`LINK_TIMEOUT(15)` 依赖 IO_LINK 链语义（本层 IO_LINK 是接受-忽略）、`PROVIDE_BUFFERS(31)/REMOVE_BUFFERS(32)` 需缓冲区环、`MSG_RING(40)` 需跨环对象；`BIND(56)`/`LISTEN(57)` 为 6.18 新增 socket 同步 opcode | 本层已有 `LX_SYS_BIND`/`LX_SYS_LISTEN` 与 `lx_sock_submit` 原语，最易诚实落地 | **选 BIND(56)/LISTEN(57)，仅 SOCKET 档编入；其余异步 opcode 本批不动** |
| opcode 号确认 | op56 对 socket fd 传 `sockaddr_in` 返回 0 并实际绑定（getsockname 有端口）；op57 对未绑定 TCP socket listen 返回 0 并自动绑随机端口；op54(socket) 传坏 fd → -EBADF、op55(no CQE)、op58/59/62 → -22、op60/61 → -14 | op56/57 `res=-EINVAL`、probe 位 0 | **BIND=56、LISTEN=57；probe 都无 34 位不变、仅 SELECT 37 位不变、仅 SOCKET 43→45（+2）、SELECT+SOCKET 46→48（+2）** |
| BIND 字段映射 | `fd@4`=socket；`addr@16`=`sockaddr*`；`off@8`=`addrlen` 数值（不是指针：off=16 成功、off=4 → -EINVAL、off=128 成功、off=256 → -EINVAL；实测 16..128 成功、15 及以下/129 及以上 → -EINVAL）；`len@24` 必须 0（len=1/16 → -EINVAL）；`addr3@48` 非 0 忽略（回 0）；`rw_flags@28`/`ioprio@2`/`buf_index@40`/`file_index/splice_fd_in@44`/`personality@42` 非 0 → -EINVAL | 无 | **同：off=addrlen 范围 [16,128] 之外 -EINVAL；len 必须 0；addr3 忽略；rw_flags/ioprio/buf_index/file_index/splice_fd_in/personality 非 0 → -EINVAL** |
| BIND 判序与错误码 | 字段闸门 -EINVAL（坏 fd+rw_flags=1 → -22、pipe+len=1 → -22）→ `addr==0` -EFAULT（坏 fd/pipe+addr=0 → -14）→ fd 解析 -EBADF（坏 fd+off=4 → -9）→ 种类 -ENOTSOCK（pipe+off=4 → -88）→ addrlen 范围 -EINVAL；拷贝失败 -EFAULT；family 非 AF_INET → -EAFNOSUPPORT（v4 socket+v6 addr len=28 → -97）；已绑定再 bind → -EINVAL(-22) | 无 | **同：prep(-EINVAL) → addr==0(-EFAULT) → pick_file(-EBADF) → 非 SOCKET(-ENOTSOCK) → addrlen [16,128](-EINVAL) → family AF_INET(-EAFNOSUPPORT) → SUB_BIND（net 错误原样透传，重复 bind 由 net 回 -EINVAL）** |
| BIND AF_UNSPEC 差异 | `AF_UNSPEC` sockaddr 实测 io_uring BIND 返回 0 | 本层 `lx_sock_addr_in` 非 AF_INET 一律 -EAFNOSUPPORT（与 `lx_bind` 一致） | **与本层 `lx_bind` 系统调用口径一致返回 -EAFNOSUPPORT，诚实记为差异（不伪造 0）** |
| LISTEN 字段映射 | `fd@4`=socket；`len@24`=backlog（len=0/1/5/255/256/1000/0x7fffffff/0x80000000/0xffffffff 全回 0，内核内部截断）；`off@8` 必须 0（off=5 → -EINVAL）；`addr@16` 必须 0（addr=1 → -EINVAL）；`addr3@48` 忽略；字段闸门同 BIND（rw_flags/ioprio/buf_index/file_index/personality/splice_fd_in 非 0 → -EINVAL） | 无 | **同：len=backlog（沿用 `lx_listen` 截断：>0x7FFFFFFF→0、>255→255）；off/addr 必须 0；字段闸门同 BIND；addr3 忽略** |
| LISTEN 判序与类型 | 字段闸门 -EINVAL 先于一切（坏 fd+off=5 → -22、坏 fd+addr=1 → -22、pipe+addr=1 → -22、udp+off=5 → -22、udp+rw_flags=1 → -22）→ fd 解析 -EBADF → 种类 -ENOTSOCK（pipe → -88）→ 非 STREAM 类型 -EOPNOTSUPP（UDP → -95）→ SUB_LISTEN；未绑定 TCP listen 自动绑随机端口并回 0；再次 listen 回 0 | 无 | **同：prep(-EINVAL，含 off/addr!=0) → pick_file(-EBADF) → 非 SOCKET(-ENOTSOCK) → stype!=STREAM(-EOPNOTSUPP) → SUB_LISTEN（自动绑由 net/lwIP 决定）** |
| SQE flags 与固定文件表 | `IOSQE_FIXED_FILE(0x1)`：`REGISTER_FILES` 注册数组后固定槽 0 可 bind/listen（回 0）；未注册固定表 → -EBADF(-9)；`IOSQE_IO_LINK(0x4)` 接受（WSL 延迟写 CQE）；未知位 `0x80` → -EINVAL(-22) | 顶层白名单仅放行部分 opcode 的 IO_LINK；`lx_uring_pick_file` 已有 | **同：FIXED_FILE 走 `lx_uring_pick_file`（未注册/坏槽 -EBADF）；IO_LINK 接受并忽略链语义（本层立即出 CQE，与 T65～T68 同口径）；未知位 -EINVAL** |
| 编译告警/档位 | — | — | **仅 SOCKET 档编入：都无 34 位、仅 SELECT 37 位、仅 SOCKET 45 位、SELECT+SOCKET 48 位** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `BIND(56)`/`LISTEN(57)` 两个 opcode，仅 SOCKET 档编入：probe 都无 34 位（不变）、仅 SELECT 37 位（不变）、
   仅 SOCKET 43→45 位（+2）、SELECT+SOCKET 46→48 位（+2）；`LINK_TIMEOUT(15)`/`PROVIDE_BUFFERS(31)`/`REMOVE_BUFFERS(32)`/`MSG_RING(40)` 仍为 0。
2. 本层 socket 域只支持 `AF_INET` IPv4；`AF_INET6` 等其它 family → `-EAFNOSUPPORT`（WSL 对 v6 socket+v6 addr 返回 0，本层无 v6 socket 支持）。
   `AF_UNSPEC`：WSL io_uring BIND 实测返回 0，本层与 `lx_bind` 系统调用口径一致返回 `-EAFNOSUPPORT`（诚实记为差异，不伪造 0）。
3. `addrlen` 对齐 WSL：`off@8` 必须落在 `[16,128]`，否则 `-EINVAL`（实测 15→-22、16→0、128→0、129→-22）；拷贝 `min(off,128)` 字节到内核栈，
   只解析 `sockaddr_in` 前 8 字节（family/port/ip，与 `lx_sock_addr_in` 同布局）；不进一步核对 `addrlen` 与具体结构体长度的语义。
4. 判序对齐 WSL 实测：BIND `prep(-EINVAL)` → `addr==0(-EFAULT)` → `pick_file(-EBADF)` → 非 SOCKET(`-ENOTSOCK`) → `addrlen` 范围(`-EINVAL`)
   → family(`-EAFNOSUPPORT`) → `SUB_BIND`；LISTEN `prep(-EINVAL，含 off/addr!=0)` → `pick_file(-EBADF)` → 非 SOCKET(`-ENOTSOCK`)
   → 非 STREAM(`-EOPNOTSUPP`) → `SUB_LISTEN`。
5. 字段闸门：BIND `len@24` 必须 0、`rw_flags@28`/`ioprio@2`/`buf_index@40`/`file_index`(含 `splice_fd_in@44`)/`personality@42` 非 0 → `-EINVAL`，
   `addr3@48` 忽略；LISTEN `len@24`=backlog 不校验、`off@8` 必须 0、`addr@16` 必须 0，其余闸门同 BIND，`addr3` 忽略。
   （既有 `CONNECT(16)` 的 prep 未查 `personality`，本批不改 CONNECT；BIND/LISTEN 按 WSL 实测查 personality。）
6. 固定文件表：`IOSQE_FIXED_FILE` 经 `lx_uring_pick_file` 解析（未注册表/坏槽 → `-EBADF`），普通 fd 与固定槽均可用；
   固定槽解析不修改 ff 表。`IOSQE_IO_LINK` 接受并忽略链语义（WSL 对 IO_LINK 延迟写 CQE，本层同步逐条执行立即出 CQE，与 T65～T68 同口径）；
   其它未知 SQE flag（如 `0x80`）→ `-EINVAL`。
7. LISTEN 非 STREAM 类型：本层在 ABI 层按 `s_fd[idx].stype != LX_SOCK_STREAM` 预判 `-EOPNOTSUPP`（WSL UDP 实测 -95），
   与 `lx_listen` 系统调用路径（交给 net/lwIP 决定）可能不同，记为差异；本批不修改 `lx_listen` 系统调用路径。
8. backlog 截断沿用 `lx_listen`：`>0x7FFFFFFF → 0`、`>255 → 255`，交给 net 的是截断后的值；WSL 对任意 u32 均返回 0（内核内部截断），
   表面读数一致但内部值不同。
9. 未绑定 socket 的 LISTEN：WSL 自动绑随机端口；本层不在 ABI 层预绑，交给 net/lwIP 的 `lwip_listen` 处理（宿主 mock 下由 `g_net_rc` 控制），
   真实自动绑行为由 lwIP 决定。
10. 已绑定 socket 再 BIND：WSL 实测 `-EINVAL`；本层由 net 服务（`lwip_bind`）返回错误映射后透传，宿主用例用 `g_net_rc=-EINVAL` 验证透传；
    LISTEN 重复 listen 同样由 net/lwIP 决定（WSL 回 0）。
11. 宿主 mock 下 BIND/LISTEN 只验证 ABI 层参数映射、判序、错误码透传与固定槽解析；真实 lwIP bind/listen 语义由既有 net 服务用例覆盖，
    本批不新增真板/QEMU net 读数。
12. 旧 `T52`/`T54 E`/`T55 H`/`T56 H`/`T57 H`/`T58 J`/`T59 H`/`T61 G`/`T63 A`/`T64 A`/`T65 A`/`T66 A`/`T67 A`/`T68 A` 段 probe keep 集与计数
    在本批订正（SOCKET 档与 SELECT+SOCKET 档加 op56/op57 位，计数 43/46→45/48；非 SOCKET 档仍 34/37）；不改系统调用号表、
    不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量 `ci_gate`/`coverage_gate`（留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t69` 经 `io_uring_setup`/`io_uring_enter` 入口断言；SOCKET 相关段包 `#if (ARKRTOS_USE_LINUX_SOCKET == 1)`）：
1. probe 与档位：八档 `REGISTER_PROBE` 计数为 都无 34 / 仅 SELECT 37 / 仅 SOCKET 45 / SELECT+SOCKET 48；SOCKET 档 op56(BIND)=1、op57(LISTEN)=1，
   无 SOCKET 档 op56/op57=0；旧 T52/T54 E/T55 H/T56 H/T57 H/T58 J/T59 H/T61 G/T63 A/T64 A/T65 A/T66 A/T67 A/T68 A keep 集与计数同步订正为 34/37/45/48。
2. BIND 成功面：建 net SOCKET(T_STREAM) → `BIND(fd, addr=sockaddr_in(127.0.0.1, 0x1F90), off=16, len=0)` → `res==0`；
   `SUB_BIND` 恰好一次，`arg[0]==net handle`、`arg[1]==0x7F000001`（host order）、`arg[2]==0x1F90`（host order）；off=17/28/110/128 均成功。
3. BIND 字段闸门面：`len=1`、`rw_flags=1`、`ioprio=1`、`buf_index=1`、`file_index=1`、`personality=1`、`splice_fd_in=1` → `-EINVAL` 且 `g_net_calls==0`；
   `addr3=1` 接受并正常完成绑定。
4. BIND 判序与错误码面：坏 fd + `rw_flags=1` → `-EINVAL`；坏 fd/pipe + `addr=0` → `-EFAULT`；坏 fd → `-EBADF`；pipe → `-ENOTSOCK`；
   坏 fd + `off=4` → `-EBADF`；pipe + `off=4` → `-ENOTSOCK`；有效 socket + `off=4`/`off=15`/`off=129`/`off=256` → `-EINVAL`；
   不可读 addr 指针 → `-EFAULT`；family=AF_INET6/AF_UNSPEC → `-EAFNOSUPPORT`；`g_net_rc=-EADDRINUSE`/`-EINVAL` 原样透传。
5. BIND 固定文件表与 flags 面：建 socket 后 `REGISTER_FILES` 注册 `fds[0]=socket fd`；`BIND(fd=0, flags=IOSQE_FIXED_FILE, addr, off=16)` → `res==0`，
   `SUB_BIND` 收到 socket 的 net 句柄；未注册固定表时 FIXED_FILE → `-EBADF`；`flags=0x80` → `-EINVAL`（不发 net）；`flags=IOSQE_IO_LINK` 接受且立即出 CQE。
6. LISTEN 成功面与字段映射：建 net SOCKET(T_STREAM) → `LISTEN(fd, len=5, off=0, addr=0)` → `res==0`，`SUB_LISTEN arg[0]==net handle`、`arg[1]==5`；
   `len=0` 成功；`len=256` → `arg[1]==255`、`len=0x80000000` → `arg[1]==0`（截断同 `lx_listen`）；`addr3=1` 忽略。
7. LISTEN 字段闸门与判序面：`off=5`、`addr=1`、`rw_flags=1`、`ioprio=1`、`buf_index=1`、`file_index=1`、`personality=1`、`splice_fd_in=1` → `-EINVAL` 且 `g_net_calls==0`
   （坏 fd/pipe/UDP 搭配这些字段仍 `-EINVAL`）；坏 fd → `-EBADF`；pipe → `-ENOTSOCK`；UDP socket → `-EOPNOTSUPP`；`g_net_rc` 错误透传。
8. LISTEN 固定文件表与 flags 面：`REGISTER_FILES` 后 `LISTEN(fd=0, flags=IOSQE_FIXED_FILE, len=5)` → `res==0`，`SUB_LISTEN arg[0]==socket net handle`；
   未注册固定表 → `-EBADF`；`flags=0x80` → `-EINVAL`；`IO_LINK` 接受。
9. 不回归面：T61 SOCKET/T62 SEND/RECV/T63 SENDMSG/RECVMSG/T64 ACCEPT/CONNECT/T65 SEND_ZC/T66 POLL/T67 TIMEOUT/T68 ASYNC_CANCEL 与既有 socket 系统调用用例 0 failed；
   BIND/LISTEN 不改变 fd 表与 socket 槽状态（失败不新增/泄漏 fd）。
10. 档位隔离面：默认档（无 SOCKET）probe 计数 34 且 op56/op57 为 0；仅 SELECT 档 37 且 op56/op57 为 0；仅 SOCKET 档 45、SELECT+SOCKET 档 48 且 op56/op57 为 1。
11. 反假绿——不得假成功：BIND/LISTEN 必须实际经 `ARKRTOS_NET_SUB_BIND`/`ARKRTOS_NET_SUB_LISTEN` 发往 net（断言 `g_net_opn`/`g_net_arg`/`g_net_calls`），
    不得在 ABI 层直接返回 0 跳过 net；任何闸门/坏 fd/家族/类型失败必须 `g_net_calls==0`。
12. 反假绿——不得跳过判序：字段闸门先于 fd、`addr==0` 先于 fd、fd 先于 addrlen、种类先于 addrlen/类型；错误码与 WSL 实测一致
    （`-EINVAL`/`-EFAULT`/`-EBADF`/`-ENOTSOCK`/`-EAFNOSUPPORT`/`-EOPNOTSUPP`）。
13. 反假绿——不得曲解字段：BIND 的 addrlen 是 `off@8` 数值（不是指针）、`len@24` 必须 0；LISTEN 的 backlog 是 `len@24`、`off@8`/`addr@16` 必须 0；
    不能把 `off` 当指针、不能把 `addr` 当 backlog。
14. 反假绿——不得破坏固定槽与白名单：固定槽解析走 `lx_uring_pick_file` 且不污染 ff 表；IO_LINK 接受忽略、未知位 `-EINVAL`；
    无 SOCKET 档不改变其它 opcode 的 switch/白名单行为。
15. 反假绿——不得引入告警或碰红线：八档 0 failed；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed；
    不改系统调用号表、不碰 17 个用户 WIP 文件、不加跳过/假绿断言。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_BIND(56u)`/`LX_URING_OP_LISTEN(57u)` 常量；`lx_uring_op_supported` SOCKET 档加 op56/op57
  （注释改为 都无 34 / 仅 SELECT 37 / 仅 SOCKET 45 / SELECT+SOCKET 48 位）；顶层 SQE flags 白名单放行 BIND/LISTEN 的 `IOSQE_IO_LINK`；
  `lx_uring_exec` 加 `case LX_URING_OP_BIND`/`case LX_URING_OP_LISTEN`（SOCKET 档 `#if` 包裹：prep 闸门、判序、FIXED_FILE、AF_INET 解析、
  `SUB_BIND`/`SUB_LISTEN`）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t69` 与 main 接线；旧各批 probe 计数与 keep 集订正为 34/37/45/48 并断言 op56/op57。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
