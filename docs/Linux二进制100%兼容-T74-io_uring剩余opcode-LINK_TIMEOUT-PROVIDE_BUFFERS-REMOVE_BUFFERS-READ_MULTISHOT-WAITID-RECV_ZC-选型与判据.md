# T74：io_uring 剩余 6 个 opcode：LINK_TIMEOUT(15) / PROVIDE_BUFFERS(31) / REMOVE_BUFFERS(32) / READ_MULTISHOT(49) / WAITID(50) / RECV_ZC(58)（选型与判据，起批前冻结）

日期：2026-12-17　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T73 后本层 io_uring 尚未编入的 6 个 opcode 仍落 `res=-EINVAL`：`LINK_TIMEOUT(15)` 依赖 IO_LINK 挂起 head 链语义、
`PROVIDE_BUFFERS(31)`/`REMOVE_BUFFERS(32)` 是缓冲环管理、`READ_MULTISHOT(49)` 是多-shot 缓冲选择读、`WAITID(50)` 是子进程等待、
`RECV_ZC(58)` 是零拷贝接收。本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针
`t74_probe4.c`～`t74_probe16.c` 实测一次性补齐这 6 个 opcode 的受限真实现（八档全编入），并如实写明边界：
`RECV_ZC` 无 zcrx 注册恒 `-EINVAL`（带 `BUFFER_SELECT` 为 `-EOPNOTSUPP`）；`WAITID` 仅在 FORK 档有子进程可等（非 FORK 档 prep 通过后恒 `-ECHILD`）；
缓冲选择仅覆盖 `RECV(27)` 与 `READ_MULTISHOT(49)`；`PROVIDE_BUFFERS` 缓冲组表为每环 8 组 × 16 缓冲定长表。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，每用例 fresh ring，`io_uring_setup` 回填 `sq_off/cq_off` 手工环，`syscall(425/426/427)`；
`t74_probe4.c`/`t74_probe5.c`/`t74_probe6.c`/`t74_probe10.c`/`t74_probe11.c`/`t74_probe12.c`/`t74_probe14.c`/`t74_probe15.c`/`t74_probe16.c`）：

| 用例 | WSL 6.18 实测 | 本层现状（T73） | 本批判定 |
|------|---------------|------------------|---------|
| 候选取舍 | 残余 opcode 恰为 15/31/32/49/50/58 六个（probe 位=0）；`RECV_ZC` 需 `IORING_REGISTER_ZCRX_IFQ(30)` 才有 zcrx，未注册恒 `-EINVAL`（带 `BUFFER_SELECT` → `-EOPNOTSUPP`） | 6 个走 `default` → `res=-EINVAL`；本层已有 `IO_LINK` 链式执行、`lx_pipe_read_pi`/`lx_sp_read_f` 非阻塞读、`lx_waitid` + `s_child[]`（FORK 档）、`lx_pidfd_lookup` | **一次性补齐 6 个 opcode，八档全编入（WAITID 的 FORK 语义挂 `ARKRTOS_USE_LINUX_FORK` 守卫）** |
| opcode 号与位 | 15/31/32/49/50/58 位=0 | 15/31/32/49/50/58 走 `default` → `res=-EINVAL` | **`LX_URING_OP_LINK_TIMEOUT (15u)` / `PROVIDE_BUFFERS (31u)` / `REMOVE_BUFFERS (32u)` / `READ_MULTISHOT (49u)` / `WAITID (50u)` / `RECV_ZC (58u)`；probe 位数四档全 +6：都无 42→48、仅 SELECT 46→52、仅 SOCKET 53→59、SELECT+SOCKET 57→63** |
| LINK_TIMEOUT 字段映射 | `addr@16`=`&__kernel_timespec`；`len@24=1`；`rw_flags@28`=timeout_flags；`off@8` 必须为 0（off=1 UPDATE → `-EINVAL`）；`fd@4` **忽略**（fd=1 合法）；`ioprio/pers/buf_index/file_index/addr3` 非 0 → `-EINVAL`；`user_data@32` 回显 | 无 | **同：`addr@16` 读 `struct __kernel_timespec`（秒/纳秒），`len==1`，`rw_flags` 为 timeout_flags，`off==0`，`fd` 忽略，其余字段非 0 → `-EINVAL`** |
| LINK_TIMEOUT flags | 合法掩码 `0x6D`（`ABS 0x1 | BOOTTIME 0x4 | REALTIME 0x8 | ETIME_SUCCESS 0x20 | MULTISHOT 0x40`）；`0x2(UPDATE)`/`0x10(LINK_TIMEOUT_UPDATE)`/`0x80` 及未知位 → `-EINVAL`；`BOOT|REAL(0xC)` → `-EINVAL`；`MULTI|ABS(0x41)` → `-EINVAL`；`ETIME_SUCCESS` 到期仍 `-62`；`MULTISHOT` 也按单次 `-62` 并取消 head | 无 | **同：`(flags & ~0x6D)!=0 || (flags & 0xC)==0xC || (flags & 0x41)==0x41` → `-EINVAL`；`ETIME_SUCCESS`/`MULTISHOT` 接受但按单次超时 `-ETIME(-62)` 并取消 head（边界）** |
| LINK_TIMEOUT 判序与链语义 | `addr==0` → `-EFAULT`（head 先被取消：head `-125`，LT `-14`）；`len!=1`（含 0）→ `-EINVAL`（head 先 `-125`，LT `-22`）；prep 校验失败若存在有效挂起 head → 先写 head `-125`（`pre_xcqe`），再写 LT 错误码；linked head（上一条 SQE 带 `IO_LINK` 且返回 `EXEC_PENDING`）挂起时 LT 登记生效：到期时 **LT `-62` 先写出，head `-125` 后写出**；head 先完成则 head CQE 先、LT `-125` 后；NOP(link)+LT（NOP 同步完成）→ NOP 0 先、LT `-125` 后；NOP(no link)+LT → NOP 0 先、LT `-22` 后；孤立 LT / 上一条非 link / 连续第二条 LT → 前两条场景 `-22` 同步先出（poll+LT+LT → `0x114 -22` 同步先出、到期 `0x113 -62`、`0x112 -125`）；head 已不存在的 LT 完成为 `-125` | 本层 `io_uring_enter` 逐条 SQE 执行，`EXEC_PENDING` 即 continue（无 pending 表） | **同：进入 exec 前若遇到 `LINK_TIMEOUT(15)`：先判是否有有效挂起 head（上一 SQE 带 `IO_LINK` 且返回 `EXEC_PENDING`）；无则 prep 错误直接主 CQE（`-EINVAL`）；有则任意 prep 失败先经 `pre_xcqe` 追加 head `-ECANCELED`；合法则登记每环 16 槽 `linkto[]` 返回 `EXEC_PENDING`；到期扫描先写 LT `-ETIME`，再取消 head 写 head `-ECANCELED`；head 先完成则 head CQE 先、扫描时 LT `-ECANCELED`** |
| PROVIDE_BUFFERS 字段映射 | `fd@4=nbufs`、`off@8=起始 bid`、`addr@16=缓冲区基址`、`len@24=单缓冲长度`、`buf_group@40=bgid`；`ioprio/pers/f28/sin/addr3` 非 0 → `-EINVAL`；`len==0` → `-EINVAL` | 无 | **同：`fd` 当 nbufs（此处 `fd` 不是文件描述符，忽略 FIXED_FILE）、`off` 当起始 bid、`addr` 基址、`len` 单缓冲长度、`buf_group(f28)` 当 bgid** |
| PROVIDE_BUFFERS 边界 | `nbufs==0 || nbufs>65536 || off>65535` → `-E2BIG(-7)`（`off=65536 nb=1` → `-7`，`off=65536 nb=0` → `-7`，off 上界检查先于 sum 检查）；`off+nbufs>65536` → `-EINVAL`（`off=65535 nb=2` → `-22`，`off=65535 nb=1` → 0）；`u64 addr+total` 回绕 → `-EOVERFLOW(-75)`；`addr+total > 0x7ffffffff000ull` → `-EFAULT(-14)`（addr=0/1/0x1000 合法，`0x7fffffffffff`、`0xfffffffffffff000` → `-14`；nbufs=65536 合法） | 无 | **同：判序 `len==0` → `-EINVAL` → `nbufs==0||nbufs>65536||off>65535` → `-E2BIG` → `off+nbufs>65536` → `-EINVAL` → 回绕 → `-EOVERFLOW` → `addr+total > 0x7ffffffff000ull` → `-EFAULT`；本层每环 8 组 × 16 缓冲定长表 `pbg[8]`（组满/表满 → `-ENOMEM`，WSL 支持 65536 缓冲注册，记为边界）** |
| REMOVE_BUFFERS | `fd@4=nbufs`、`buf_group@40=bgid`；`len/off/addr/addr3/ioprio/pers/sin/f28(f28 是 bgid)` 非 0 → `-EINVAL`；`nbufs==0` → `-EINVAL`；组不存在 → `-ENOENT(-2)`；返回 `min(nbufs,count)`（空组 remove 返回 0） | 无 | **同：`fd=nbufs`、`f28=bgid`；`len/off/addr/addr3/ioprio/pers/sin` 非 0 → `-EINVAL`；`nbufs==0` → `-EINVAL`；组不存在/空 → `-ENOENT`；返回实际移除数 `min(nbufs,count)`，组保留（计数清零）** |
| RECV(27)+BUFFER_SELECT | 必须 `sflags & BUFFER_SELECT(0x20)` 才走缓冲选择；`RECV` prep `off!=0 || sin!=0` → `-EINVAL`；addr 忽略（非 0 仍挂起）；组缺/空 → `-ENOBUFS(-105)`；`want = (len!=0) ? len : pb->len`，**不按 buf.len 截断**（`len=16,buflen=4,数据8` → res=8）；成功后 pop，`cq_flags = F_BUFFER(1)|(bid<<16)`（可见 flags 如 `0x50005`=bid5）；`recv select rw_flags=1` 接受（res=0） | T62 RECV 无 BUFFER_SELECT 语义（flags 校验 `BUFFER_SELECT` 未放行 → `-EINVAL`） | **同：顶层 flags 校验放行 `BUFFER_SELECT(0x20)`，仅 `RECV(27)` 与 `READ_MULTISHOT(49)` 允许（`RECV_ZC` → `-EOPNOTSUPP`，其余 → `-EINVAL`）；RECV 走缓冲选择时从组取 head 缓冲作目标地址、`want=(len==0)?pb->len:len` 不截断，成功 `cq_flags=F_BUFFER|(bid<<16)`，非 PEEK 时 pop；不模拟 Linux 额外 `0x4(F_SOCK_NONEMPTY)`（记为边界）** |
| READ_MULTISHOT(49) | 必须 `sflags & BUFFER_SELECT(0x20)` 否则 `-EINVAL`；`len!=0`/`addr!=0`/`ioprio!=0`/`pers!=0`/`f28!=0` → `-EINVAL`；`addr3`/`file_index`/`off` **忽略**；fd pick_file 失败 `-EBADF`；kind 非 PIPE_R/SOCKPAIR → `-EBADFD(-77)`；组缺/空 → `-ENOBUFS`；表满 `-ENOMEM`；空管挂起无 CQE；写数据后扫描：每成功读一次 pop 一个缓冲并写 CQE `res=rc, flags=F_MORE(2)|F_BUFFER(1)|(bid<<16)`；一次 enter 产出两条成功 + 尾部一条 `res=-ENOBUFS flags=0` 并清条目（循环每轮先检查组空→emit `-105` 清条目 break，再读；每轮最多 8 次）；EOF 有缓冲时 `res=0 flags=0` 清条目；`ASYNC_CANCEL` user_data 命中 → 主 CQE 0 + xcqe 目标 `-125` | 无 | **同：每环 16 槽 `mshot[]`；提交校验后登记返回 `EXEC_PENDING`；扫描循环每轮先查组空 → emit `-ENOBUFS flags=0` 清条目 break，再读；最多 8 次；`rc>0` pop + `F_MORE|F_BUFFER|(bid<<16)`；`rc==0` emit 0 清；`-EAGAIN` 保留 pending；其他负 emit 清** |
| WAITID(50) 字段与 options | `fd@4=id(pid)`、`len@24=idtype`、`file_index@44=options`、`off@8=infop 指针`；`addr/f28/addr3/ioprio/pers` 非 0 → `-EINVAL`；`infop=0` 合法（不写 info）；options 合法掩码 `WNOHANG 1 | WSTOPPED 2 | WEXITED 4 | WCONTINUED 8 | WNOWAIT 0x01000000 | WNOTHREAD 0x20000000 | WALL 0x40000000 | WCLONE 0x80000000`；未知位 → `-EINVAL`；必须至少含 `WEXITED|WSTOPPED|WCONTINUED(0xE)` 之一否则 `-EINVAL`（仅 WNOHANG / 仅 WNOWAIT → `-22`）；`WCLONE && !WALL` → `-ECHILD(-10)` | 本层 syscall `lx_waitid` 已实现（FORK 档，仅 `WEXITED|WNOHANG|WNOWAIT`，`LX_MAX_CHILD=4`） | **同：字段/options 校验；`infop` 可 0；`WSTOPPED`/`WCONTINUED` 接受但本层无停止/继续事件（边界：仅退出子可命中，单独 WSTOPPED/WCONTINUED 且存在僵尸子 → `-ECHILD`，与 WSL 一致）** |
| WAITID idtype 与语义 | `P_ALL(0)` → 任意；`P_PID(1)`：`id<=0` → `-EINVAL`；`P_PGID(2)` → `-ECHILD(-10)`（id=0/1 均 `-10`）；`P_PIDFD(3)`：`id<=0` → `-EINVAL`，否则 `lx_pidfd_lookup` 取 pid；其他 → `-EINVAL`；同步命中退出子：写 info（128B 清零、`signo=17`、`errno=0`、`code=CLD_EXITED(1)`/`CLD_KILLED(2)`、`pid`、`uid=0`、`status=exit_code&0xFF`）→ `copy_to_user` 失败 `-EFAULT` 不回收；非 `WNOWAIT` 清 `s_child[slot].used`；返回 0；无任何可等子 → `-ECHILD`；仅活子无事件：`WNOHANG` → 若 infop≠0 写 128B 全零（失败 `-EFAULT`）返回 0；否则登记 `wid[]` pending（满 `-ENOMEM`）返回 `EXEC_PENDING`，子退出后扫描写 `res=0` + info | 无 | **同：每环 16 槽 `wid[]` + 辅助 `lx_uring_waitid_probe` 镜像 `lx_waitid` 扫描；异步子退出由退出钩子 `arkrtos_linux_abi_on_task_exit` 唤醒 submitter（匹配 `s_uring_wait` 登记）；非 FORK 档 prep 通过后恒 `-ECHILD`** |
| RECV_ZC(58) | 干净布局（addr/len16/ioprio0/f28 0）、ioprio=2、msg_flags=1、addr!=0、len=0、addr=0、regular file、坏 fd、pipe **全部 `-EINVAL(-22)`**；带 `BUFFER_SELECT(0x20)` → `-EOPNOTSUPP(-95)`（在 exec 顶部 flags 校验提前返回） | 无 | **同：无 zcrx 注册，恒 `-EINVAL`；带 `BUFFER_SELECT` → `-EOPNOTSUPP`（文档标注边界：不做 ZCRX 注册）** |
| ASYNC_CANCEL 扩展 | mshot 可被 user_data/OP(49) 取消（主 CQE 0 + xcqe `-125`）；LT 不在取消扫描范围（按 user_data 取消 LT → 主 CQE `-ENOENT(-2)`，head 仍被 LT 取消）；取消 head poll → 取消 CQE 0 先写、xcqe `0x401 -125`、随后 linkto 扫描 `0x402 -125`（顺序匹配） | T68/T73 扫 poll→epw→timeout→fut | **同：ASYNC_CANCEL 追加扫 `mshot[]` 与 `wid[]`（不扫 `linkto[]`）；扫描序 poll → epw → timeout → fut → mshot → wid** |
| SQE flags 顶层 | `IO_LINK(0x4)` 放行；`0x80` 等未知位 → `-EINVAL`；`BUFFER_SELECT(0x20)` 仅 RECV/READ_MULTISHOT 放行，RECV_ZC → `-EOPNOTSUPP`，其余 → `-EINVAL`；`IO_LINK|FIXED_FILE` 仍拒绝 | 顶层白名单按 `IO_LINK` 放行各 opcode、未知位 `-EINVAL` | **同：先 `((uint32)sflags & ~(FIXED_FILE|IO_LINK|BUFFER_SELECT))!=0` → `-EINVAL`；`IO_LINK` 白名单加 6 个新 opcode；`BUFFER_SELECT` 分支：RECV_ZC → `-EOPNOTSUPP`，其余非 RECV/49 → `-EINVAL`** |
| 编译告警/档位 | — | — | **八档全编入（不挂 SELECT/SOCKET 守卫；WAITID 子进程扫描挂 `ARKRTOS_USE_LINUX_FORK` 守卫，非 FORK 档 `-ECHILD`）；probe 计数四档全 +6（都无 48、仅 SELECT 52、仅 SOCKET 59、SELECT+SOCKET 63）；八档 0 告警** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `LINK_TIMEOUT(15)`/`PROVIDE_BUFFERS(31)`/`REMOVE_BUFFERS(32)`/`READ_MULTISHOT(49)`/`WAITID(50)`/`RECV_ZC(58)` 六个 opcode，八档全编入：probe 计数四档全 +6（都无 42→48、仅 SELECT 46→52、仅 SOCKET 53→59、SELECT+SOCKET 57→63）；6 个位全档为 1。
2. `LINK_TIMEOUT(15)`：仅挂在“上一条 SQE 带 `IO_LINK` 且返回 `EXEC_PENDING`”的挂起 head 上；孤立 LT / 上一条非 link / 连续第二条 LT → 主 CQE `-EINVAL`（并取消既有有效挂起 head，经 `pre_xcqe` 先写 head `-ECANCELED` 再写 LT 主 CQE）；`off!=0`（UPDATE）→ `-EINVAL`（不做 `LINK_TIMEOUT_UPDATE`）；flags 合法掩码 `0x6D`，`BOOT|REAL` 与 `MULTI|ABS` → `-EINVAL`，`ETIME_SUCCESS`/`MULTISHOT` 接受但按单次 `-ETIME` 取消 head（边界）；`fd` 忽略；到期扫描先写 LT `-ETIME` 再写 head `-ECANCELED`；head 先完成则 head CQE 先、扫描时 LT `-ECANCELED`；每环 16 槽 `linkto[]`（满 `-ENOMEM`）；不做超时 `UPDATE`/`MULTISHOT` 计数。
3. `PROVIDE_BUFFERS(31)`/`REMOVE_BUFFERS(32)`：缓冲组表每环 8 组 × 16 缓冲定长表 `pbg[8]`（总静态 RAM ≈ 8×(16×16B)≈2KB，每缓冲 `{addr,len,bid}` 16B）；`nbufs`/`off` 边界按 WSL 精确判序（`len==0` → `-EINVAL`，`nbufs==0||nbufs>65536||off>65535` → `-E2BIG`，`off+nbufs>65536` → `-EINVAL`，u64 回绕 → `-EOVERFLOW`，`addr+total>0x7ffffffff000ull` → `-EFAULT`）；但落表时组内超出 16 缓冲或表满 → `-ENOMEM`（WSL 可注册 65536 缓冲，记为边界）；`REMOVE_BUFFERS` 删组内全部/前 n 个，返回 `min(nbufs,count)`，组不存在/空 → `-ENOENT`；缓冲内容不做真实拷贝。
4. `RECV(27)` 带 `BUFFER_SELECT(0x20)`：仅 `RECV` 与 `READ_MULTISHOT(49)` 走缓冲选择（`RECVMSG`/`SEND`/其他 opcode 带 `BUFFER_SELECT` → `-EINVAL`，记为边界）；`want=(len==0)?pb->len:len` 不按 `pb->len` 截断；成功后 pop（非 `MSG_PEEK`），`cq_flags=F_BUFFER(1)|(bid<<16)`；不模拟 Linux 额外的 `0x4(F_SOCK_NONEMPTY)`；不支持 multishot `RECV`（每次一条）。
5. `READ_MULTISHOT(49)`：仅 `LX_FD_PIPE_R` 与 `LX_FD_SOCKPAIR`（其他 kind → `-EBADFD(-77)`，坏 fd/固定槽坏 → `-EBADF`）；每环 16 槽 `mshot[]`（满 `-ENOMEM`）；扫描每条每次最多 8 次读；成功 CQE `flags=F_MORE(2)|F_BUFFER(1)|(bid<<16)`；EOF 有缓冲时 `res=0 flags=0` 清条目；缓冲组耗尽/为空 → `res=-ENOBUFS flags=0` 清条目；`ASYNC_CANCEL` 命中清条目并追加 xcqe `-ECANCELED`；不支持 `RECV_MULTISHOT(59?)`/其他对象。
6. `WAITID(50)`：仅在 `ARKRTOS_USE_LINUX_FORK == 1` 档有子进程可等（非 FORK 档 prep 通过后恒 `-ECHILD`）；仅 `WEXITED` 可命中（退出子），`WSTOPPED`/`WCONTINUED` 接受但本层无停止/继续事件；`P_ALL`/`P_PID`/`P_PIDFD` 支持，`P_PGID` → `-ECHILD`（对齐 WSL 实测）；`WCLONE && !WALL` → `-ECHILD`；`infop=0` 合法不写 info；同步命中写 128B `siginfo`（`signo=17/errno=0/code=CLD_EXITED(1)/pid/uid=0/status`），`copy_to_user` 失败 `-EFAULT` 不回收子槽；非 `WNOWAIT` 回收 `s_child[slot].used`；仅活子无事件时 `WNOHANG` 写 128B 全零返回 0，否则登记每环 16 槽 `wid[]` 返回 `EXEC_PENDING`，由退出钩子唤醒 submitter 后再在 enter 扫描写出 `res=0` + info；退出码未上报档（`EXIT_CODE` 未设）→ `-EIO` 不回收。
7. `RECV_ZC(58)`：本层无 zcrx 注册（`IORING_REGISTER_ZCRX_IFQ` 未实现），恒 `-EINVAL`；带 `BUFFER_SELECT(0x20)` → `-EOPNOTSUPP`。
8. `ASYNC_CANCEL` 扫描序扩展为 poll → `epw[]` → timeout → `fut[]` → `mshot[]` → `wid[]`；不扫 `linkto[]`（按 user_data 取消 LT → 主 CQE `-ENOENT`，head 仍由 LT 超时取消，对齐 WSL）；mshot/wid 的 FD 位不匹配（无文件/任意 fd 不解析）；OP 位 mshot 比对 49、wid 比对 50。
9. 惰性扫描口径同 T66/T67/T72/T73：pending 完成（LT 到期、mshot 可读、wid 子退出）只在下次 `io_uring_enter`（普通与 GETEVENTS 重放两处）扫描时写出 CQE；若提交者任务正阻塞在该环 GETEVENTS 等待且 `s_uring_wait` 匹配，退出钩子/唤醒逻辑会 `arkrtos_task_wakeup_internal` 唤醒它去重扫；CQ 满计 overflow 丢弃并清条目。
10. 静态 RAM 总增：每环 `pbg[8]` ≈2KB + `linkto[16]`≈320B + `mshot[16]`≈640B + `wid[16]`≈640B + `pre_xcqe[4]` + 状态字段；`LX_URING_MAX=4` 环总计约 15KB（A7 8MB RAM 可承受；若 A7 LX 档出现既有 `arkrtos_log.c` 无锁缺陷假红，按 T72/T73 先例处理并如实记录，本批不改 WIP 文件 `arkrtos_log.c`）。
11. 关闭/释放环时新增表全部清零（`lx_uring_clear_tables` 与 `arkrtos_linux_abi_reset` 同步清零），不泄漏、不残留；`wid[]` 残留被退出钩子扫描时校验 `submitter` 有效且 `s_uring_wait` 匹配才唤醒。
12. 顶层 flags 校验重写：先 `((uint32)sflags & ~(FIXED_FILE|IO_LINK|BUFFER_SELECT))!=0` → `-EINVAL`；`IO_LINK` 白名单加入 6 个新 opcode（保留原 `IO_LINK|FIXED_FILE` 拒绝、RECV 不在 IO_LINK 白名单）；`BUFFER_SELECT` 仅 RECV/READ_MULTISHOT（RECV_ZC → `-EOPNOTSUPP`，其余 → `-EINVAL`）。
13. 宿主用例覆盖：PROVIDE/REMOVE 全部字段闸门与边界（`len==0`、`nbufs` 0/65537、`off` 65535/65536、sum、回绕、`addr` 越界、组满 `-ENOMEM`、组不存在/空 `-ENOENT`、返回值 `min`）；RECV buffer-select（`want` 规则、不截断、bid 标志位、pop、PEEK 不 pop、组空 `-ENOBUFS`、`off/sin` 非 0 `-EINVAL`、非 socket `-ENOTSOCK`）；READ_MULTISHOT（必须 BUFFER_SELECT、全部字段闸门、`addr3/sin/off` 忽略、非 PIPE/SPAIR `-EBADFD`、坏 fd `-EBADF`、空管挂起、两条成功+尾部 `-ENOBUFS`、EOF 0、表满 `-ENOMEM`、ASYNC_CANCEL）；LINK_TIMEOUT（字段/flags 全部、`addr==0`/`len!=1` 取消 head 判序、孤立/非 link/连续 LT `-EINVAL`、linked head 挂起到期 LT `-62` 后 head `-125`、head 先完成 LT `-125`、NOP+LT 场景）；WAITID（FORK 档全字段/options/idtype/infop/同步命中/回收/WNOWAIT/WNOHANG/异步 pending/退出钩子唤醒/`-ECHILD`/`-EFAULT`/表满；非 FORK 档 `-ECHILD`）；RECV_ZC（`-EINVAL`/`-EOPNOTSUPP`）；ASYNC_CANCEL 扫 mshot/wid；关闭环清表；probe 计数 48/52/59/63；旧 T52…T73 keep 集与计数同步订正。
14. 不回归面：T52～T73 既有 io_uring opcode 与 syscall 用例 0 failed；`RECV` 非 buffer-select 行为不变；`io_uring_op_supported` 注释计数同步更新为 48/52/59/63。
15. 本批按用户指示**全部功能做完后统一测试**（实现 + 宿主用例 + 覆盖率补测 + 八档构建 + 三门禁 + A7 + 全量 `ci_gate.py --jobs 8`，门禁串行），一次性回填文档并逐文件 `git add` 提交推送；覆盖率基线 97.60 只升不降、不改阈值、禁 `--update`；不碰 17 个用户 WIP 文件，不 add `docs/api/Ark RTOS_API参考.md`。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t74` 经 `io_uring_setup`/`io_uring_enter` 入口断言，八档全编入全档执行真路径）：
1. probe 与档位：八档 `REGISTER_PROBE` 计数为 都无 48 / 仅 SELECT 52 / 仅 SOCKET 59 / SELECT+SOCKET 63；四档 op15/31/32/49/50/58 全=1；
   旧 T52/T54 E/…/T73 keep 集与计数同步订正。
2. PROVIDE_BUFFERS 面：`len==0` → `-EINVAL`；`nbufs=0`/`nbufs=65537`/`off=65536` → `-E2BIG(-7)`；`off=65535,nbufs=2` → `-EINVAL`；
   `off=65535,nbufs=1` → 0；`addr+total` 回绕 → `-EOVERFLOW(-75)`；`addr=0x7fffffffffff`/`0xfffffffffffff000` → `-EFAULT(-14)`；
   `addr=0/1/0x1000` 合法；`ioprio/pers/f28?`（f28 是 bgid）/`sin/addr3` 非 0 按实测；组满/表满 → `-ENOMEM`。
3. REMOVE_BUFFERS 面：`len/off/addr/addr3/ioprio/pers/sin` 非 0 → `-EINVAL`；`nbufs==0` → `-EINVAL`；组不存在/空 → `-ENOENT(-2)`；
   返回 `min(nbufs,count)`（provide 3 个 remove 2 → 2，再 remove 5 → 1，再 remove 1 → 0）。
4. RECV+BUFFER_SELECT 面：`want=(len==0)?pb->len:len` 不截断（`len=16,buflen=4,数据8` → res=8）；成功 `cq_flags==F_BUFFER|(bid<<16)`；
   pop 后下一缓冲 bid 递增；`PEEK` 不 pop；`off!=0 || sin!=0` → `-EINVAL`；组缺/空 → `-ENOBUFS(-105)`；非 socket → `-ENOTSOCK`；
   坏 fd → `-EBADF`；无 `BUFFER_SELECT` 时旧 RECV 行为不变。
5. READ_MULTISHOT 面：无 `BUFFER_SELECT` → `-EINVAL`；`len/addr/ioprio/pers/f28` 非 0 → `-EINVAL`；`addr3`/`sin`/`off` 忽略；
   坏 fd → `-EBADF`；regular file → `-EBADFD(-77)`；组缺/空 → `-ENOBUFS`；空管挂起当次无 CQE；写数据后一次 enter 产出两条成功
   （`res==rc`、`flags==F_MORE|F_BUFFER|(bid<<16)`）+ 尾部 `res==-ENOBUFS flags==0` 并清条目；EOF → `res==0 flags==0` 清条目；
   第 17 条挂起 → `-ENOMEM`；`ASYNC_CANCEL` 命中清条目。
6. LINK_TIMEOUT 面：`off!=0`（UPDATE）→ `-EINVAL`；`len!=1` → `-EINVAL`；`addr==0` → `-EFAULT`；flags `0x2/0x10/0x80`/`0xC`/`0x41` → `-EINVAL`；
   合法 `0x1/0x4/0x8/0x20/0x40` 接受；`fd=1` 忽略合法；`ioprio/pers/f28/bindex/findex/addr3` 非 0 → `-EINVAL`；linked head（poll 挂起）+ LT →
   LT 到期扫描先 LT CQE `res==-62` 后 head CQE `res==-125`；head 先完成 → head 0 先、LT `-125` 后；孤立 LT（poll 无 link）→ poll 0 先、LT `-22` 后；
   NOP(link)+LT → NOP 0 先、LT `-125` 后；poll+LT+LT → LT2 `-22` 同步先出、到期 LT1 `-62`、head `-125`；`addr==0` 的 LT + 挂起 head → head `-125` 先、LT `-14` 后。
7. WAITID 面（FORK 档）：字段 `addr/f28/addr3/ioprio/pers` 非 0 → `-EINVAL`；options 未知位/缺 `0xE` → `-EINVAL`；`WCLONE&&!WALL` → `-ECHILD(-10)`；
   `idtype=2(P_PGID)` → `-ECHILD`；`idtype=9` → `-EINVAL`；`P_PID`/`P_PIDFD` `id<=0` → `-EINVAL`；`infop=0` 合法；
   子退出后同步命中：返回 0、info `signo=17/code=1/pid/status`、非 `WNOWAIT` 回收子槽（二次 WAITID → `-ECHILD`）、`WNOWAIT` 不回收；
   `infop` 坏指针 → `-EFAULT` 不回收；仅活子 `WNOHANG` → 写 128B 全零返回 0；仅活子非 `WNOHANG` → 挂起返回 `EXEC_PENDING`，子退出后 enter 扫描写出
   `res==0` + info；无子 → `-ECHILD`；16 槽满 → `-ENOMEM`。非 FORK 档：prep 通过后恒 `-ECHILD`。
8. RECV_ZC 面：干净布局 → `-EINVAL(-22)`（ioprio/msg_flags/addr/len/坏 fd/regular file/pipe 均 `-EINVAL`）；带 `BUFFER_SELECT` → `-EOPNOTSUPP(-95)`。
9. ASYNC_CANCEL 面：挂起 mshot 被 user_data/OP(49) 取消 → 主 CQE 0 + xcqe 目标 `-125` 清条目；挂起 wid 被 user_data/OP(50) 取消同样；
   按 user_data 取消 LT → 主 CQE `-ENOENT(-2)`，head 仍由 LT 超时取消（顺序：取消 CQE 先、xcqe `-125`、LT 扫描 `-62`/`-125`）。
10. 扫描与清理面：普通路径与 GETEVENTS 重放路径均扫描 `mshot[]`/`wid[]`/`linkto[]` 写出 CQE；CQ 满计 overflow 丢弃并清条目；
    关闭环后重开新环，`ASYNC_CANCEL(ANY)` 不命中旧环残留，`linkto`/`mshot`/`wid` 不泄漏。
11. 不回归面：T52～T73 既有 io_uring 与 syscall 用例 0 failed；`lx_waitid` 行为不变。
12. 反假绿——不得假成功：PROVIDE/REMOVE 必须真实维护组表（pop 后 bid 变化、remove 返回值随 count 变化），不得恒回 0；
    RECV buffer-select 必须真把数据读进 `pb->addr` 并回显真实 `bid` 标志位；READ_MULTISHOT 必须真读到 pipe/socketpair 数据，空管必须挂起当次无 CQE；
    LINK_TIMEOUT 必须真在到期扫描时先写 LT `-62` 再取消 head `-125`，不得立即回 0；WAITID 必须真扫 `s_child[]` 并写 128B info，不得假 `res=0`。
13. 反假绿——错误面不得缺：`-EINVAL`/`-EFAULT`/`-E2BIG`/`-EOVERFLOW`/`-ENOENT`/`-ENOBUFS`/`-EBADF`/`-EBADFD`/`-ECHILD`/`-ETIME`/`-ECANCELED`/`-ENOMEM`/`-EOPNOTSUPP`
    与 §1.2 判序与资源边界一致；表满（16 槽/8 组×16 缓冲）必须真实 `-ENOMEM`。
14. 反假绿——不得引入告警：八档 0 failed；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 全量零告警；
    `icount_stack_gate` 10 passed / 0 failed；`tools/qemu_a7_linux_gate.py` 通过。
15. 反假绿——覆盖率与范围：全量 `ci_gate.py --jobs 8 --timeout 2400` 须 0 failed、`coverage_gate` ≥97.60（禁 `--update`、
    不改阈值）、`doc-index` 通过（`api-doc` 因用户 WIP 注释预期 stale 失败，如实说明）；不改系统调用号表、不碰 17 个用户
    WIP 文件；`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 保持纯 CRLF，
    `docs/README.md`/`docs/README.en.md`/`docs/已知限制.md` 保持纯 LF，本判据文档纯 CRLF。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：6 个新 opcode 常量 + `BUFFER_SELECT`/`F_BUFFER` 常量、TIMEOUT/WAITID 标志常量；
  `lx_uring_pbuf_group_t`/`lx_uring_mshot_t`/`lx_uring_wid_t`/`lx_uring_linkto_t` 类型、`lx_uring_t` 新表与 `prev_*`/`pre_xcqe`
  字段、`lx_uring_clear_tables` 清零；`lx_uring_op_supported` 无条件加 6 opcode（注释 48/52/59/63）；顶层 flags 校验重写
  （BUFFER_SELECT 仅 RECV/READ_MULTISHOT、RECV_ZC -EOPNOTSUPP）；`RECV` 缓冲选择；5 个新 exec case（PROVIDE/REMOVE/READ_MULTISHOT/
  WAITID、另 RECV_ZC 在 exec 校验）；`lx_uring_waitid_probe`（FORK 守卫）；`lx_uring_mshot_scan`/`lx_uring_wid_scan`/
  `lx_uring_linkto_scan` 与 `lx_uring_timeout_next_ms` 扩展；`io_uring_enter` 普通/GETEVENTS 重放扫描与 `pre_xcqe` 写出、
  `prev_*` 链状态；`ASYNC_CANCEL` 扫 `mshot[]`/`wid[]`；退出钩子唤醒 `wid[]` submitter；`lx_uring_emit_cqe`/`lx_uring_head_find`/
  `lx_uring_link_cancel_head` 等辅助。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t74`（含 `t_t74cov` 如需）与 main 接线；旧各批 probe keep 集/计数订正。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
