# T72：io_uring 异步 epoll_wait：EPOLL_WAIT(59)（选型与判据，起批前冻结）

日期：2026-12-17　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T71 后本层 io_uring 的 `EPOLL_WAIT(59)` 仍落 `res=-EINVAL`（probe 位为 0）；本批按 WSL2 Ubuntu 24.04（内核
6.18.58.1-microsoft-standard-WSL2）探针 `t72_probe2.c`/`t72_probe3.c`/`t72_probe4.c` 实测补齐其受限真实现：
复用 T37 既有 epoll 对象（`s_ep[]`）与事件写出/ONESHOT/ET 推进逻辑，抽 `lx_ep_send_events` 核心与 syscall `epoll_wait`
共用；有就绪事件时立即 CQE `res=count`，无就绪事件时登记每环固定 16 槽 pending 表 `epw[]`（返回 `EXEC_PENDING`），
每次 `io_uring_enter` 与 GETEVENTS 重放扫描写出 CQE；扩展 T68 `ASYNC_CANCEL` 扫描 `epw[]`；仅 SELECT 档编入，
非 SELECT 档保持单条 `-EINVAL`；边界如实写明。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，按 `io_uring_setup` 回填的 `sq_off/cq_off` 映射手工环，`syscall(425/426/427)`；
`epoll_create1(291)`、`epoll_ctl(233)`、管道就绪源；`IORING_REGISTER_PROBE` 在 T71 口径下 op59 `EPOLL_WAIT` 位为 0、
op58 `RECV_ZC` 位为 0）：

| 用例 | WSL 6.18 实测 | 本层现状（T71） | 本批判定 |
|------|---------------|------------------|---------|
| 候选取舍 | 残余 opcode：`LINK_TIMEOUT(15)` 依赖 IO_LINK 链语义、`PROVIDE_BUFFERS(31)/REMOVE_BUFFERS(32)` 需 pbuf 环、`READ_MULTISHOT(49)` 需多-shot、`WAITID(50)` 需子进程等待、`FUTEX_*`(51..53) 需等待队列跨唤醒、`RECV_ZC(58)` 需 zcrx 注册；`EPOLL_WAIT(59)` 的完成语义 = `epoll_sendevents`（就绪即回 `res=count`，无就绪 `-EAGAIN` 转异步等待），可完全复用 T37 epoll 对象 + T66/T67 pending 扫描 + T68 ASYNC_CANCEL | 本层已有 `s_ep[LX_EP_MAX]`（T37，含 `lx_ep_calc_out`/`lx_ep_event_write`/`lx_epoll_wait_core`）、每环 `poll[16]`/`tmo[16]` pending 表与扫描接线、`xcqe[]` 取消追加 CQE | **选 EPOLL_WAIT(59)，仅 SELECT 档编入；其余残余 opcode 本批不动** |
| opcode 号与位 | op59 位=0；op58/op60..62 已位=1 | op59 走 `default` → `res=-EINVAL` | **`LX_URING_OP_EPOLL_WAIT (59u)`；probe 位数 都无 39（不变）、仅 SELECT 42→43（+1）、仅 SOCKET 50（不变）、SELECT+SOCKET 53→54（+1）** |
| 字段映射 | `opcode=59`，`fd@4`=epoll fd，`addr@16`=用户 `struct epoll_event*` 数组，`len@24`=maxevents（int32 解释）；`user_data@32` 回显 | 无 | **同：`fd@4` 经 `lx_uring_pick_file`（`FIXED_FILE` 走固定槽），`addr@16` 用户事件数组，`len@24` 按 int32 作 maxevents** |
| prep 闸门 | `off@8=1`、`rw_flags@28=1`、`buf_index@40=1`、`splice_fd_in/file_index@44=1` 任一非 0 → `-EINVAL(-22)`；`addr3@48=1` 忽略（`res=1` 正常完成）；`ioprio@2=1` → `-EINVAL`；`personality@42..43=1` → `-EINVAL`；`fd` 不在 prep 校验 | 顶层 SQE flags 白名单按 opcode 放行 `IO_LINK` | **同：`off`/`f28`/`bindex`/`sin` 非 0 → `-EINVAL`；`ioprio`/`personality` 非 0 → `-EINVAL`；`addr3` 忽略** |
| SQE flags | `0x1(FIXED_FILE)` 未注册槽 → `-EBADF(-9)`，注册 epfd 到槽 0 后 `fd=0,flags=0x1` 成功 `res=1`；`0x80` → `-EINVAL(-22)`；`0x4(IO_LINK)`/`0x8(HARDLINK)`/`0x10(ASYNC)` 接受（完成推迟到后续 enter/worker，`enter` 当次无 CQE）；`0x20(BUFFER_SELECT)` → `-EOPNOTSUPP(-95)`；`0x40(CQE_SKIP_SUCCESS)` 成功且无 CQE（事件仍写出） | 顶层白名单按 opcode 放行 `IO_LINK`，其它未知位 `-EINVAL` | **同：加 EPOLL_WAIT 进 `IO_LINK` 白名单（接受并忽略链语义，同 T65–T71 口径），`FIXED_FILE` 走 `lx_uring_pick_file`，其余未知位 `-EINVAL`；WSL 的 `0x8`/`0x10`/`0x40` 与 `0x20→-95` 记边界** |
| 判序：fd 先于 maxev | `maxev=0 + fd=9999` → `-EBADF(-9)`；`fd=-1` → `-EBADF`；`maxev=0 + fd=pipe` → `-EINVAL`；`fd=pipe`（就绪/未就绪）→ `-EINVAL`；`fd=pipe + addr=1`（就绪）→ `-EINVAL` | `lx_uring_pick_file` 失败 `-EBADF` | **同：prep 闸门 → `lx_uring_pick_file`（`-EBADF`）→ 非 `LX_FD_EPOLL`（`-EINVAL`）→ maxev 校验（`-EINVAL`）→ 写出/登记** |
| 判序：maxev 先于 addr | `maxev=0`（就绪）→ `-EINVAL`；`maxev=0 + addr=1` → `-EINVAL`；`maxev=0 + addr=0` → `-EINVAL`；`maxev=-1(0xFFFFFFFF)` → `-EINVAL`；`maxev=INT_MAX` → `-EINVAL` | 无 | **同：`maxev<=0 || maxev>LX_EP_MAX_EVENTS` → `-EINVAL`（先于任何写用户数组）** |
| maxevents 上界 | `maxev=178956970` 接受（就绪 `res=1`）；`maxev=178956971` → `-EINVAL`（`EP_MAX_EVENTS = INT_MAX / sizeof(struct epoll_event) = 2147483647/12 = 178956970`） | `epoll_wait_core` 上限是 `LX_EP_WATCH_MAX` | **同：io_uring 路径按 `EP_MAX_EVENTS=178956970` 校验（不复用 syscall 的 `LX_EP_WATCH_MAX` 上限），实际写出数 ≤ 已就绪 watch 数 ≤ `LX_EP_WATCH_MAX`** |
| addr 校验时机 | `addr=0`/`addr=1` 就绪 → `-EFAULT(-14)`（CQE res）；`addr=1` 未就绪 → 无 CQE（pending）；`addr=0` 未就绪 → 无 CQE（pending），随后就绪 → CQE `res=-14` 且 user_data 回显 | `epoll_wait_core` 对 `uev==0` 提交时即 `-EFAULT` | **同 WSL：EPOLL_WAIT 不在提交时对 `addr` 做零指针前置拒绝（`access_ok` 语义），无就绪照样登记 pending；有就绪写用户数组失败（`addr==0`/坏指针）→ CQE `res=-EFAULT` 并移出 pending** |
| 无就绪 / 有就绪 / 多事件 | 无就绪提交 → 当次无 CQE；源就绪后 `io_uring_enter(fd,0,0,0)` → CQE `res=1`，`events=EPOLLIN`、`data` 一致；提交时已就绪 → 同次 CQE `res=1`；两源均就绪 → `res=2` 且两条 `epoll_event` 正确；`maxev=1` 两源就绪 → `res=1` 且只写首条 | `lx_epoll_wait_core` 已有相同事件写出/推进循环 | **同：抽出 `lx_ep_send_events(oi,uev,maxev)` 核心：按 watch 顺序写 `min(就绪,maxev)` 条并推进 ONESHOT/ET，返回条数（写失败返回负 errno）；`count>0` 返回 `count`；`count==0` 登记 pending** |
| ONESHOT / ET | `EPOLLONESHOT` 首次 wait 得 `res=1`，再 wait 无 CQE（pending） | T37 既有 ONESHOT `disarmed`/ET `et_last` 语义 | **同：复用 `lx_ep_send_events`，只有成功写出才对 ONESHOT/`et_last` 推进（同 syscall 口径）** |
| 异步取消 | 挂起 EPOLL_WAIT `ud=0x777`，提交 `ASYNC_CANCEL(opcode=14, addr=0x777)` → 先 `ud=0x778 res=0`（取消 CQE），再 `ud=0x777 res=-125(-ECANCELED)` | T68 已扫 `poll[]`（SELECT 档）与 `tmo[]` | **同：ASYNC_CANCEL 增加扫 `epw[]`（`#if SELECT`）：FD 位按 epoll fd 解析后 `ofd` 比对，OP 位比对 `59`，USERDATA/USER_DATA 位比对 `epw->user_data`；命中追加 `-ECANCELED` 到 `xcqe[]` 并清条目；扫描序 poll → epw → timeout** |
| 固定文件 | `REGISTER_FILES` 注册 epfd 到槽 0 后 `fd=0,flags=FIXED_FILE` 成功 `res=1`；未注册槽 0/槽 5 → `-EBADF` | `lx_uring_pick_file(oi, is_fixed, fd)` 既有 | **同：走 `lx_uring_pick_file`，未注册/越界槽 → `-EBADF`** |
| 编译告警/档位 | — | — | **仅 SELECT 档编入 `lx_uring_op_supported`；非 SELECT 档 op59 走 `default` → `-EINVAL`、probe 位 0；八档 0 告警** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `EPOLL_WAIT(59)` 一个 opcode 且仅 SELECT 档编入：probe 都无 39 位（不变）、仅 SOCKET 50 位（不变）、
   仅 SELECT 42→43 位（+1）、SELECT+SOCKET 53→54 位（+1）；非 SELECT 档 `res=-EINVAL`（同 T66/T67 的 `POLL_ADD`/`TIMEOUT_REMOVE` 口径）。
   `LINK_TIMEOUT(15)`/`PROVIDE_BUFFERS(31)`/`REMOVE_BUFFERS(32)`/`READ_MULTISHOT(49)`/`WAITID(50)`/`FUTEX_*`(51..53)/`RECV_ZC(58)` 仍为 0。
2. 本层没有内核异步 worker：无就绪事件时把请求登记到每环固定 16 槽 `epw[]`（满 → `-ENOMEM`，同 T66/T67 定长表边界），
   只在每次 `io_uring_enter`（普通路径与 GETEVENTS 重放路径）扫描本环 pending 表时求值并写 CQE；两次 enter 之间源就绪
   不会主动写 CQE，要等下一次 enter（`submit=0` 也可）——与 T66/T67 惰性扫描口径一致，记为边界。
3. `epw[]` 只记 epoll fd 号、不持有 epoll 文件引用：扫描时 `lx_fd_find(epfd)` 查不到或种类已不是 `LX_FD_EPOLL` → 写一条
   `res=-EBADF` 的 CQE 并清除条目（WSL 持有文件引用，关闭 fd 后请求仍在原 epoll 实例上等待，记为差异）。
4. `maxevents` 上界按 `EP_MAX_EVENTS = INT_MAX/12 = 178956970` 校验（超出/≤0 → `-EINVAL`）；本层实际写出条数不超过
   该 epoll 实例的已就绪 watch 数（≤ `LX_EP_WATCH_MAX`），不会越界写用户数组；`maxev` 大于就绪数时按就绪数返回。
5. `addr`（用户事件数组）不在提交时做零指针前置拒绝：无就绪时照样登记 pending；就绪后写用户数组失败（`addr==0`）→
   CQE `res=-EFAULT` 并移出 pending（对齐 WSL `access_ok` 放行 NULL、写时才 EFAULT 的实测；本层 syscall `epoll_wait` 的
   `uev==0` 立即 `-EFAULT` 口径不动，两条路径各自保留原口径）。
6. ET/ONESHOT 语义沿用 T37 `lx_ep_send_events`（原 `epoll_wait_core` 循环原样抽出）：只有成功写出的事件才推进 ONESHOT
   `disarmed` 与 ET `et_last`；`et_last` 水平触发近似等 T37 既有边界不变。
7. SQE flags：`FIXED_FILE(0x1)` 走固定槽解析，`IO_LINK(0x4)` 放行并忽略链语义（同 T65–T71），`0x80` 等未知位 → `-EINVAL`；
   WSL 实测接受的 `HARDLINK(0x8)`/`ASYNC(0x10)`/`CQE_SKIP_SUCCESS(0x40)` 与 `BUFFER_SELECT(0x20)→-EOPNOTSUPP` 在本层一律 `-EINVAL`（差异记边界）。
8. prep 闸门按 WSL 6.18 实测：`off`/`rw_flags`/`buf_index`/`splice_fd_in(file_index)` 非 0 → `-EINVAL`，`ioprio!=0`、`personality!=0` → `-EINVAL`，
   `addr3` 忽略（`addr3=1` 仍正常完成）；判序 prep 闸门 → `pick_file`（`-EBADF`）→ 非 epoll 种类（`-EINVAL`）→ maxev 校验（`-EINVAL`）
   → 写出/登记。
9. `ASYNC_CANCEL` 扫描序扩展为 poll 表 → `epw[]` 表 → timeout 表；命中追加 CQE `res=-ECANCELED(-125)` 并清条目；
   FD 位按 epoll fd 的 `ofd` 比对（epfd 关闭/解析不到 → 不匹配），OP 位比对 opcode `59`。
10. 关闭/释放环时 `epw[]` 条目随既有 teardown 清零（与 `poll[]`/`tmo[]` 同处），不泄漏、不残留。
11. 宿主用例覆盖就绪立即完成、无就绪 pending + 后续 `enter(0)` 扫描完成、多事件与 `maxev` 截断、ONESHOT 二次挂起、
    字段闸门集合、判序（fd/maxev/addr/非 epoll/坏 fd）、`maxev` 边界（0/-1/INT_MAX/178956970/178956971）、`addr=0`/`addr=1`、
    `FIXED_FILE` 注册与未注册槽、`IO_LINK`/`0x80`、`ASYNC_CANCEL` 取消 pending EPOLL_WAIT、非 SELECT 档 op59 `-EINVAL`、
    关闭环清表；不新增真板/QEMU 读数。
12. 旧 `T52`/`T54 E`/`T55 H`/`T56 G`/`T57 H`/`T58 J`/`T59 H`/`T60 I`/`T61 G`/`T63 A`/`T64 A`/`T65 A`/`T66 A`/`T67 A`/`T68 A`/
    `T69 P`/`T70 P` 段 probe keep 集订正：加 op59 断言（SELECT 档 1 / 非 SELECT 档 0），计数 仅 SELECT 42→43、
    SELECT+SOCKET 53→54，都无 39 与仅 SOCKET 50 不变；不改系统调用号表、不触碰 17 个用户 WIP 文件。
13. 本批按用户指示**全部做完（实现+宿主用例+八档+三门禁）后一次性跑全量 `ci_gate.py --jobs 8`**（含 `coverage_gate` 与
    `doc-index`；覆盖率基线 97.60 只升不降、不改阈值、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t72` 经 `io_uring_setup`/`io_uring_enter` 入口断言；SELECT 档执行真路径，非 SELECT 档断言 `-EINVAL` 与 probe 位 0）：
1. probe 与档位：八档 `REGISTER_PROBE` 计数为 都无 39 / 仅 SELECT 43 / 仅 SOCKET 50 / SELECT+SOCKET 54；SELECT 档 op59(EPOLL_WAIT)=1、
   非 SELECT 档 op59=0；旧 T52/T54 E/…/T70 P keep 集与计数同步订正并断言 op59。
2. 成功面（SELECT 档）：提交 EPOLL_WAIT 时源已就绪 → 同次 CQE `res==1`，用户数组 `events==EPOLLIN`、`data` 与 `epoll_ctl` 注册值一致；
   多源就绪 → `res==2` 且两条事件正确；`maxev=1` 两源就绪 → `res==1` 且只写首条；`maxev=178956970` 就绪 → `res==1`。
3. 异步 pending 面（SELECT 档）：无就绪提交 → 无 CQE（不写假完成）；写管道使就绪后 `io_uring_enter(fd,0,0,0)` → CQE `res==1`
   且 user_data 回显、事件写出；两轮独立 pending 均可完成；`EPOLLONESHOT` 首次 `res==1`、二次挂起无 CQE。
4. 字段闸门面：`off=1`/`rw_flags=1`/`buf_index=1`/`splice_fd_in=1`/`addr3=1`/`ioprio=1`/`personality=1` 分别单测，
   前四与后二 → `-EINVAL`、`addr3=1` 忽略（就绪成功 `res==1`）；`flags=0x80` → `-EINVAL`；`flags=IO_LINK` 放行（接受并出结果）；
   `FIXED_FILE` 未注册槽 → `-EBADF`，注册 epfd 到槽 0 后 `fd=0,flags=FIXED_FILE` 成功 `res==1`。
5. 判序与错误面：`fd=9999`/`fd=-1` → `-EBADF`；`maxev=0 + fd=9999` → `-EBADF`（fd 先于 maxev）；`fd=pipe` → `-EINVAL`；
   `maxev=0`/`-1`/`178956971`/`INT_MAX` → `-EINVAL`；`maxev=0 + addr=1`/`maxev=0 + addr=0` → `-EINVAL`（maxev 先于 addr）；
   `addr=0` 就绪 → `-EFAULT`；`addr=1` 就绪 → `-EFAULT`；`addr=0` 无就绪 → 先挂起无 CQE，就绪后 CQE `res==-EFAULT`。
6. 取消面（SELECT 档）：挂起 EPOLL_WAIT `ud=0x777` 后提交 `ASYNC_CANCEL(addr=0x777)` → 取消 CQE `res==0` 之后追加 CQE
   `ud==0x777 res==-ECANCELED(-125)`；取消后条目清除不再出 CQE；`ASYNC_CANCEL` 的 OP 位（len 低 8 位=59）与 FD 位（epfd）匹配可用。
7. 清理面：关闭环后重开新环，`ASYNC_CANCEL(ANY)` 不命中旧环 `epw[]` 残留条目（扫描 `epw[]` 同样不触发写旧 CQ）。
8. 档位隔离面：非 SELECT 档提交 EPOLL_WAIT → 单条 `res==-EINVAL`，probe op59=0（都无/仅 SOCKET 计数不变）。
9. 不回归面：T52～T71 既有 io_uring opcode 用例（POLL_ADD/TIMEOUT/ASYNC_CANCEL/MSG_RING/READV_FIXED/PIPE 等）0 failed；
   既有 syscall `epoll_wait`/`epoll_pwait` 用例 0 failed（抽出 `lx_ep_send_events` 后语义不变）。
10. 反假绿——不得假成功：有就绪事件必须真实经 `lx_ep_send_events` 写出用户 `epoll_event`（断言 events/data）并推进 ONESHOT；
    无就绪必须真挂起（断言当次无 CQE），不得直接回 `res=0` 或假计数；pending 完成必须由后续 enter 扫描真实就绪触发。
11. 反假绿——错误面不得缺：`-EINVAL`/`-EBADF`/`-EFAULT`/`-ENOMEM`（表满）/`-ECANCELED` 与 §1.2 判序一致；
    `epw[]` 表满（16 槽全挂起后第 17 条）真实返回 `-ENOMEM`；不得把非 epoll fd 或未注册固定槽写成功。
12. 反假绿——不得引入告警：八档 0 failed；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 全量零告警；`icount_stack_gate` 10 passed / 0 failed。
13. 反假绿——覆盖率：本批收尾一次性跑全量 `ci_gate.py --jobs 8` 须 0 failed、`coverage_gate` ≥97.60（禁 `--update`、不改阈值）、
    `doc-index` 通过（`api-doc` 因用户 WIP 注释预期 stale 失败，如实说明）。
14. 反假绿——范围纪律：不改系统调用号表、不碰 17 个用户 WIP 文件、不改无关代码；README 两处索引与路线图/已知限制回填一致。
15. 反假绿——编译一致性：`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 保持纯 CRLF，
    `docs/README.md`/`docs/README.en.md`/`docs/已知限制.md` 保持纯 LF，本判据文档纯 CRLF。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_EPOLL_WAIT(59u)`、`LX_URING_EPW_MAX(16u)`、`LX_EP_MAX_EVENTS(178956970u)` 常量；
  `lx_uring_epw_t` 与 `lx_uring_t.epw[]` 表、teardown 清零；`lx_ep_send_events` 从 `lx_epoll_wait_core` 抽出的共用核心；
  `lx_uring_epw_scan` 与 `io_uring_enter` 两处扫描接线；`lx_uring_exec` 的 `case LX_URING_OP_EPOLL_WAIT`、顶层 flags 白名单放行
  `IO_LINK`、`lx_uring_op_supported` 的 SELECT 档分支；`ASYNC_CANCEL` 扩展扫 `epw[]`。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t72`（含 `t_t72cov` 如需）与 main 接线；旧各批 probe keep 集/计数订正。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
