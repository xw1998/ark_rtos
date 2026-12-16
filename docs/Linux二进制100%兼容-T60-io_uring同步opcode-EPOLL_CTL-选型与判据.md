# T60：io_uring 同步 opcode 扩展：EPOLL_CTL（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

本层 io_uring 已有 31 个同步 opcode 真实现（T52–T59），但 `EPOLL_CTL(29)` 仍落 `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t60_probe.c`～`t60_probe7.c`
实测与 Linux 6.18 `io_uring/epoll.c` `fs/eventpoll.c` 源码判序，补齐 `EPOLL_CTL`：
复用本层 epoll 对象（`LX_FD_EPOLL`/`s_ep`）与 T37 的 ET/ONESHOT 语义，把 `epoll_ctl` 的
ADD(1)/DEL(2)/MOD(3) 接到 io_uring 提交环上。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`）：

| 用例 | WSL 6.18 实测 | 本层现状（T59） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`EPOLL_CTL=29` | 可用：ADD/MOD/DEL 均成功回 0，epoll_wait 收得到事件 | `-EINVAL` | **做成真实现** |
| `EPOLL_CTL` 字段：`fd@4`=epfd、`len@24`=op（ADD=1/DEL=2/MOD=3）、`off@8`=目标 fd、`addr@16`=用户 `struct epoll_event`（12 字节 packed：u32 events + u64 data） | `off=0x100000000\|pp0`（低 32=pp0）ADD/DEL 均成功（高位截断）；`off=0x80000000\|pp0`（int32 为负）DEL → `-EBADF`（截断后有符号） | `-EINVAL` | **同字段；`off` 取低 32 位按 int32 解析** |
| `EPOLL_CTL` `ioprio!=0` / `buf_index!=0` / `splice_fd_in!=0`（含 `file_index`） | `-EINVAL`(22)；坏 epfd 配 `buf_index=1` 仍 `-EINVAL`（prep 先于 fd） | — | **同判序** |
| `EPOLL_CTL` `rw_flags@28` / `addr3@48` | MOD `rw_flags=1` → 0（忽略）；`addr3=1` → 0（忽略） | — | **忽略，不校验** |
| `EPOLL_CTL` `IOSQE_FIXED_FILE` | `flags=FIXED` + `fd=epfd`（普通 fd）→ 0（FIXED 位被忽略，仍按普通 fd 解析）；`flags=FIXED` + `fd=0`（stdin）→ `-EINVAL`（不是固定槽） | 本层全局只认 FIXED 位（非 FIXED 位全 `-EINVAL`，T59 边界 6） | **op29 忽略 FIXED 位按普通 fd 解析；其余 flags 全局口径不变（边界 2）** |
| `EPOLL_CTL` 事件拷贝与判序 | 非 DEL 先拷事件：坏 epfd+`addr=0` → `-EFAULT`(14)；坏 target+`addr=0` → `-EFAULT`；`target==epfd`+`addr=0` → `-EFAULT`；非法 op+`addr=0` → `-EFAULT`；`addr=0`+`buf_index=1` → `-EINVAL`。DEL 不读事件：`DEL addr=0` 成功；坏 epfd+DEL `addr=0` → `-EBADF`；`DEL target==epfd` → `-EINVAL` | — | **判序：prep 字段 → 事件拷贝（非 DEL）→ epfd → 目标 fd → op → 表操作** |
| `EPOLL_CTL` epfd 解析 | 坏 epfd → `-EBADF`(9)（坏 epfd+坏 op 也 `-EBADF`）；非 epoll 的合法 fd → `-EINVAL`(22)（非 epoll+坏 op 也 `-EINVAL`） | — | **同** |
| `EPOLL_CTL` 目标 fd | 坏 fd `-1`/`999` → `-EBADF`；`target==epfd` → `-EINVAL`（ADD 与 DEL 均如此）；坏 op(9)+坏 target → `-EBADF`（目标解析先于 op 校验）；坏 op+`target==epfd` → `-EINVAL`；坏 op+好 target → `-EINVAL` | — | **同判序：目标 fd 解析先于 op 合法性** |
| `EPOLL_CTL` 表操作 | ADD 已 watch 同一 fd → `-EEXIST`(17)；MOD/DEL 未 watch → `-ENOENT`(2)；ADD/MOD 成功后 epoll_wait 按数据回显 events/data；DEL 后不再报 | — | **同** |
| `EPOLL_CTL` 事件位 `EPOLLEXCLUSIVE(0x20000000)` | ADD 带 EXCL/EXCL\|ONESHOT/EXCL\|ET 均 0；MOD 带 EXCL\|OUT、EXCL\|IN → `-EINVAL`(22) | 本层 epoll 不识别 EXCLUSIVE 位 | **MOD/DEL 带 EXCL → `-EINVAL`；ADD 接受并原样存（边界 3）** |
| `EPOLL_CTL` 事件掩码全位 `0x7fffffff` / `0x70000000` | `-EINVAL`（组合位校验）；单个未知位如 `0x08000000`、`0x60000000`、`0xa0000000` 反而接受 | 本层 T37 epoll 不做位级掩码校验 | **不逐位复刻（边界 3）** |
| `EPOLL_CTL` 事件读失败 | `addr=1` → `-EFAULT`；MOD 未 watch 且 `addr=0` → `-EFAULT`（拷贝先于查表） | — | **同** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `EPOLL_CTL(29)` 一个同步 opcode；其余 SQE opcode（`POLL_ADD`(6)/`TIMEOUT`(11)/`MSG_RING`(40) 等）仍 `res=-EINVAL`，
   `lx_uring_op_supported` 只多标这一位（由 31 位变 32 位）。
2. SQE flags 沿本层全局口径（T53/T59 边界）：只认 `IOSQE_FIXED_FILE(0x1)`，其余位一律 `-EINVAL`；
   WSL 对 `IOSQE_ASYNC`/`IOSQE_IO_LINK`/`IOSQE_IO_DRAIN` 等接受，属全局既有差异，本批不动。
   op29 对 FIXED 位按 WSL 实测**忽略**（epfd 与目标 fd 都按普通 fd 解析，不查固定文件表）。
3. 事件掩码位级校验未逐位复刻：本层沿用 T37 epoll 语义（只理解 IN/OUT/ERR/HUP/RDHUP/ONESHOT/ET，
   其余位原样存表不回读给用户），WSL 对 `0x7fffffff`/`0x70000000` 等组合回 `-EINVAL` 在本层不触发；
   只钉住 WSL 明确且简单的规则：MOD/DEL 事件带 `EPOLLEXCLUSIVE(0x20000000)` → `-EINVAL`，ADD 接受并原样存。
4. 判序按 WSL 实测：prep 字段（`ioprio`/`buf_index`/`splice_fd_in`(=file_index) 非 0）→ `-EINVAL`；
   非 DEL 先拷 12 字节 `struct epoll_event`（`addr=0`/不可拷 → `-EFAULT`）；
   再 epfd（不存在 `-EBADF`、不是 epoll fd `-EINVAL`、ep 槽无效 `-EBADF`）；
   再目标 fd（`off` 低 32 位按 int32，`<0` 或 `lx_sel_open` 不认 → `-EBADF`，`fd==epfd` → `-EINVAL`）；
   再校验 op ∈ {ADD,DEL,MOD}（否则 `-EINVAL`）；最后表操作。
5. DEL 不读 `addr@16`（忽略事件指针）；MOD/DEL 未 watch 回 `-ENOENT`；ADD 重复回 `-EEXIST`。
6. 复用本层 epoll 对象（`LX_FD_EPOLL`/`s_ep`/`lx_ep_event_read`）与 T37 的 ET/ONESHOT 语义；
   与 syscall `epoll_ctl` 共用表操作核心 `lx_ep_apply`，事件源覆盖沿用 T37（`lx_sel_open` 认的对象）。
7. syscall 版 `epoll_ctl` 既有判序保持 T37 原样（先 op 校验再目标 fd 等），仅共享表操作核心；
   新增的「MOD/DEL 带 EPOLLEXCLUSIVE → `-EINVAL`」对两个入口一致（T37 既有断言未使用该位）。
8. 本层不建异步等待队列：io_uring 同步内联执行，epoll 就绪位由后续 `epoll_wait` 观察得到，
   与 WSL 的 `io_epoll_ctl` 内联语义一致（都只改 epoll 表，不挂起）。
9. `io_uring` 的 `EPOLL_CTL` 与 syscall `epoll_ctl` 差异仅判序（见 4 与 7）；WSL 源码 `io_uring/epoll.c`
   调 `do_epoll_ctl` 的公共判序，两入口在 WSL 上等价，本层 syscall 侧保持 T37 口径不动，避免改红既有断言。
10. 不改系统调用号表、不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量 `ci_gate`/`coverage_gate`
    （留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。
11. 旧 `T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` 段 probe keep 集在本批订正为 32 位（加 29）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t60` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. `ADD` 成功面：建 epoll fd + 管道；sqe `fd=epfd`、`len=EPOLL_CTL_ADD`、`off=pp[0]`、`addr=&event{EPOLLIN,data=0x1234}` → `res=0`、`user_data` 回显；写管道 1 字节后 `epoll_wait` 回 1 且 events 含 `EPOLLIN`、data=`0x1234`；未写时 `epoll_wait` 回 0。
2. `MOD`/`DEL` 成功面：`MOD` 改 `events=EPOLLOUT`、`data=0x5678` → `res=0`，写端可写后 `epoll_wait` 回 1 且 events 含 `EPOLLOUT`、data=`0x5678`；`DEL`（`addr=0`）→ `res=0`，之后 `epoll_wait` 回 0，再 `DEL` 回 `-ENOENT`；`DEL` 后 `ADD` 可成功。
3. prep 字段闸门：`ioprio=1`、`buf_index=1`、`splice_fd_in=1` 各自 → `-EINVAL`（含坏 epfd 配 `buf_index=1` 仍 `-EINVAL`：prep 先于 fd）；`rw_flags=1`、`addr3=1` 被忽略（MOD/ADD 仍成功）。
4. 事件拷贝先于一切 fd/op 校验：非 DEL 时 `addr=0` 配坏 epfd、坏目标 fd、`target==epfd`、非法 op 一律 `-EFAULT`；`addr=1` 配合法参数 → `-EFAULT`；DEL 配 `addr=0` 不返回 `-EFAULT`（走正常表操作或后续 errno）。
5. 错误与判序面：坏 epfd(`999`) → `-EBADF`（无论 op 好坏）；非 epoll 的合法 fd 作 epfd → `-EINVAL`；坏目标 fd(`-1`/`999`) → `-EBADF`（即使 op=9）；`target==epfd` → `-EINVAL`（ADD 与 DEL）；非法 op(`9`) + 合法 epfd+目标 → `-EINVAL`；`ADD` 已 watch 同一 fd → `-EEXIST`；`MOD`/`DEL` 未 watch → `-ENOENT`。
6. `off` 低 32 位截断：`off=0x100000000|pp[0]` 的 ADD/DEL 成功；`off=0x80000000|pp[0]`（int32 负）→ `-EBADF`。
7. `IOSQE_FIXED_FILE` 忽略：`flags=FIXED` + `fd=epfd` + 合法参数 → 成功（按普通 fd）；CQE `user_data` 回显。
8. `MOD` 带 `EPOLLEXCLUSIVE(0x20000000)` → `-EINVAL`；`ADD` 带 `EPOLLEXCLUSIVE|EPOLLOUT` → 成功（事件位原样存）。
9. `lx_uring_op_supported`：`REGISTER_PROBE` 对 op 29 标 1；既有 31 位仍为 1；`T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` 段循环订正为 32 位 keep 集合并断言 op29=1；仍不支持位（6/11/40 等）为 0。
10. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
    `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
11. 不得只返回 0 不挂表：ADD 后必须有真实事件就绪（写管道后 `epoll_wait` 报 `EPOLLIN`），data 必须等于用户内存里的值；MOD 必须改 events 与 data；DEL 后 `epoll_wait` 必须不再报且再 DEL `-ENOENT`。
12. 不得忽略 `addr@16`：非 DEL 且 `addr=0`/`addr=1` 必须 `-EFAULT`；事件 events/data 必须从用户 12 字节结构读出（两处不同 data 分别验）。
13. 不得颠倒判序：`addr=0` + 坏 epfd / 坏 target / `target==epfd` / 非法 op 必须 `-EFAULT`；`addr=0` + `buf_index=1` 必须 `-EINVAL`；DEL + `addr=0` 不得 `-EFAULT`。
14. op 校验不得先于目标 fd 解析：非法 op + 坏目标 fd 必须 `-EBADF`；非法 op + `target==epfd` 必须 `-EINVAL`；非法 op + 好目标才 `-EINVAL`。
15. 不得把 `off@8` 当 64 位或无符号：`off=0x100000000|target` 必须走目标 target 成功；`off=0x80000000|target` 必须 `-EBADF`（int32 负）。
16. 不得在 MOD 放过 `EPOLLEXCLUSIVE`：MOD 带 `0x20000000` 必 `-EINVAL`；ADD 带 `0x20000000` 必成功（证明不是一刀切拒绝）。
17. 不得改红既有 epoll 断言：T37/T32/T31/T36 等既有 `epoll_ctl`/`epoll_wait`（含 ET/ONESHOT/临时掩码）宿主断言 0 failed；syscall 判序不变。
18. 不得把未实现 opcode 标进 `lx_uring_op_supported`；T52 probe 断言 op6/op62=0 不得变红；不改号表/不碰 17 个 WIP 文件。
19. ADD 同一 fd 两次必须 `-EEXIST`（不是覆盖）；MOD 未 watch 不得新增表项（后续仍 `-ENOENT`）。
20. `MOD`/`DEL` 未 watch 不得误报成功；`MOD` 对已 watch 项必须清 `et_last`/`disarmed`（沿用 T37 语义：MOD 重新 arm，ONESHOT 可再次报）。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：T60 实现（`lx_ep_apply` 表操作核心、`lx_uring_exec` 的 `EPOLL_CTL(29)` case、`lx_uring_op_supported` 32 位、`LX_EPOLLEXCLUSIVE` 常量）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t60` 用例、main 接线、`T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` probe keep 集订正为 32 位并断言 op29=1。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
