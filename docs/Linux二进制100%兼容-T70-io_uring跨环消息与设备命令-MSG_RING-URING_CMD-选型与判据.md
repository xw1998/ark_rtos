# T70：io_uring 跨环消息与设备命令：MSG_RING(40)/URING_CMD(46)（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T69 后本层 io_uring 已有 48 个 opcode（SELECT+SOCKET）/ 37 位（仅 SELECT）/ 45 位（仅 SOCKET）/ 34 位（都无），
但 Linux 6.18 的跨环消息 `MSG_RING(40)` 与设备命令通道 `URING_CMD(46)` 仍落 `res=-EINVAL`（probe 位为 0）。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t70_probe.c`～`t70_probe4.c` 实测补齐
`MSG_RING(40)`/`URING_CMD(46)` 的受限真实现：MSG_RING 在对端（或自身）io_uring 环的 CQ 上**真实投递一条 CQE**
（跨环写目标环用户内存、自环按 WSL 顺序先目标后主 CQE），URING_CMD 做参数门面与文件解析后如实回 `-EOPNOTSUPP`
（本层没有任何文件类型实现 `uring_cmd`），两者八档全编入，并如实写明边界。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`IORING_REGISTER_PROBE`：
`last_op=62 ops_len=63`，op0..62 supported 位全=1，旧用户态 `/usr/include/linux/io_uring.h` 只到 54）：

| 用例 | WSL 6.18 实测 | 本层现状（T69） | 本批判定 |
|------|---------------|------------------|---------|
| 候选取舍 | 残余 opcode：`LINK_TIMEOUT(15)` 依赖 IO_LINK 链语义（本层 IO_LINK 是接受-忽略）、`PROVIDE_BUFFERS(31)/REMOVE_BUFFERS(32)` 需缓冲区环、`READ_MULTISHOT(49)`/`WAITID(50)`/`FUTEX_*`(51..53) 需 multishot/wait 对象、op58～62 尚无公开命名；`MSG_RING(40)` 只需两个本层已有的 io_uring 环对象，`URING_CMD(46)` 可做参数门面 + 文件解析后如实回 `-EOPNOTSUPP` | 本层已有 `lx_uring_t s_uring[4]`、`LX_FD_URING`、`lx_uring_pick_file` 与每 CQE 的 `lx_uring_notify` 原语 | **选 MSG_RING(40)/URING_CMD(46)，八档全编入；其余异步 opcode 本批不动** |
| opcode 号确认 | op40 对目标环 fd 返回 0 并在目标环 CQ 投递 CQE；op46 对常规文件/pipe/eventfd 回 `-EOPNOTSUPP(-95)`、坏 fd 回 `-EBADF(-9)`；op58/59/62 → -22、op60/61 → -14 | op40/op46 `res=-EINVAL`、probe 位 0 | **MSG_RING=40、URING_CMD=46；probe 都无 34→36（+2）、仅 SELECT 37→39（+2）、仅 SOCKET 45→47（+2）、SELECT+SOCKET 48→50（+2）** |
| MSG_RING 字段映射 | `fd@4`=目标 io_uring fd；`off@8`=**目标 CQE 的 user_data**（u64 全 64 位：off=0x1122334455667788 → 目标 CQE ud 原样）；`len@24`=**目标 CQE 的 res**（int32 截断：0x7fffffff→2147483647、0x80000000→-2147483648、0xffffffff→-1、0x80604050→-2141175728）；`user_data@32`=源 CQE 的 user_data；`rw_flags@28`=`msg_flags`；目标 CQE `flags=0` | 无 | **同：off=目标 CQE user_data、len=目标 CQE res（int32）、user_data=源 CQE user_data、rw_flags=msg_flags；成功时源 CQE `res=0`、目标 CQE `res=(int32)len`/`ud=off`/`flags=0`** |
| MSG_RING msg_flags 合法值 | 合法只有 0 与 `2`（SEND_FD）；`1`/`3`/`4`/`8`/`0x10`/`0x20`/`0x40`/`0x80` → `-EINVAL(-22)` 且目标无 CQE；`2` 在 WSL 上把 `file_index@44` 原样复制进目标 CQE 的 `flags`（fi=1→flags=0x1、fi=7 越界仍 flags=0x7），且实测**并未真正把文件装进目标固定表**（随后对目标固定槽 0..3 投 READ 全部 `-EBADF(-9)`）、源/目标未注册固定表也照回 0 | 无 | **本批只做数据路径 `msg_flags=0`；`msg_flags=2`（SEND_FD）如实返回 `-EOPNOTSUPP`（不伪造文件投递）；其余值 `-EINVAL`；边界与差异如实写入 §1.2** |
| MSG_RING 自环顺序 | `fd`=源环自己：源环 CQ 先出现目标 CQE（`#0 res=len flags=0 ud=off`），后出现源主 CQE（`#1 res=0 ud=user_data`） | 无 | **同：自环时先写目标 CQE 再写主 CQE（用同一 `cq_tail_local` 顺序写出，CQ 满各自计 overflow）** |
| MSG_RING 跨环与非环 fd | 跨环：目标环 CQ 出现 CQE（ud=off、res=(int32)len、flags=0），源环主 CQE `res=0`；非环 fd（pipe/常规文件/socket/eventfd）→ `-77`（`-EBADFD`）；坏 fd 9999 → `-9`（`-EBADF`）；CQ 满：目标 16 槽连发 40 条，目标收到 16 条（0..15），源 40 条全部 `res=0`（内核走 overflow 队列） | 无 | **同：pick_file 失败 `-EBADF`；`f->kind != LX_FD_URING` → `-LX_EBADFD(77)`；跨环直接按目标环 `cq_va` 头尾写目标 CQ 并 `lx_uring_notify(目标)`；目标 CQ 满时只对目标 `cq_va+16` overflow 计数并丢弃该目标 CQE，源仍 `res=0`；目标环 CQ 未 mmap（`cq_va==0`）→ `-EFAULT`（本层无 overflow 队列，边界）** |
| MSG_RING prep 闸门与判序 | 合法 fd 下：`addr@16!=0`、`ioprio@2!=0`、`buf_index@40!=0`、`personality@42!=0`、`file_index@44!=0`（`msg_flags=0` 时）→ `-EINVAL` 且目标无 CQE；`off` 合法不闸门；判序实测：坏 fd + `ioprio=1` → `-22`（prep 先于 fd），坏 fd + `msg_flags=1` → `-9`，坏 fd + `addr=1` → `-9`（fd 解析先于 msg_flags/addr） | 无 | **判序：`ioprio`/`personality` 非 0 → `-EINVAL` → `lx_uring_pick_file`（`-EBADF`）→ `msg_flags`（0 通过、2 → `-EOPNOTSUPP`、其它 `-EINVAL`）→ `addr`/`buf_index`/`file_index` 非 0 → `-EINVAL` → 目标非环 `-EBADFD` → 目标 `cq_va==0` `-EFAULT`（`buf_index`/`file_index` 与 fd 的相对判序 WSL 未单独探，按同组后于 fd 记边界）** |
| MSG_RING SQE flags 与固定文件表 | `IOSQE_FIXED_FILE(0x1)` 未注册固定表 → `-EBADF(-9)`；`0x2`/`0x4`/`0x8`/`0x10`/`0x40` 接受且正常出 CQE；`0x20` → `-95`；`0x80` → `-22`；WSL 上 `IORING_REGISTER_FILES` 注册 io_uring fd 自身返回 -1/EBADF（两次独立探针一致），故 WSL 上无法用固定槽指向目标环 | 顶层白名单仅放行部分 opcode 的 IO_LINK；`lx_uring_pick_file` 已有，`REGISTER_FILES` 接受任意 fd 槽（含环 fd 副本） | **同：FIXED_FILE 走 `lx_uring_pick_file`（未注册/坏槽 `-EBADF`）；IO_LINK 接受并忽略链语义（本层立即出 CQE，与 T65～T69 同口径）；其它未知位 `-EINVAL`（WSL 接受的 0x2/0x8/0x10/0x40 与 0x20→-95 记为差异）；固定槽指向环 fd 在本层可用（WSL 注册环 fd 失败，记为差异）** |
| URING_CMD 文件类型与错误码 | 常规文件/pipe/eventfd → `-EOPNOTSUPP(-95)`；坏 fd 9999 → `-EBADF(-9)`；`IOSQE_FIXED_FILE` 未注册 → `-EBADF`，注册后常规文件固定槽 → `-EOPNOTSUPP`；socket（TCP/UDP）实测：cmd_op 0→0、1→0、2→-95、3→`-92(-ENOPROTOOPT)`、4→`-22`、5..10→-95 | 本层无任何文件类型实现 `uring_cmd` | **同：所有文件种类一律 `-EOPNOTSUPP`（含 socket）；坏 fd/未注册固定槽 `-EBADF`；socket 的 6.18 差异（cmd_op 0/1 回 0、3 回 -92、4 回 -22）如实写入 §1.2，不伪造 0** |
| URING_CMD prep 闸门与判序 | 合法文件下 `ioprio=1` → `-EINVAL`；`personality=1` → `-EINVAL`（且坏 fd+`ioprio=1`/`personality=1` 仍 `-EINVAL`，prep 先于 fd）；坏 fd → `-EBADF`；`addr`/`off`(cmd_op)/`len`/`buf_index`/`file_index`/`uring_cmd_flags@28` 对常规文件均忽略（仍 -95） | 无 | **同：`ioprio`/`personality` 非 0 → `-EINVAL` → `lx_uring_pick_file`（`-EBADF`）→ 一律 `-EOPNOTSUPP`；其余字段忽略（不校验、不读用户内存）** |
| URING_CMD SQE flags | socket 上：`0x1` 未注册 → `-9`；`0x2`/`0x4`/`0x8`/`0x10` 接受；`0x20` → `-22`；`0x40 CQE_SKIP_SUCCESS` → 无 CQE | 顶层白名单同左 | **同：FIXED_FILE 走 `lx_uring_pick_file`、IO_LINK 接受忽略、其它未知位 `-EINVAL`（WSL 的 0x2/0x8/0x10/0x40 差异记边界）** |
| 编译告警/档位 | — | — | **八档全编入（不依赖 SELECT/SOCKET）：都无 36 位、仅 SELECT 39 位、仅 SOCKET 47 位、SELECT+SOCKET 50 位** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `MSG_RING(40)`/`URING_CMD(46)` 两个 opcode，八档全编入：probe 都无 34→36 位（+2）、仅 SELECT 37→39 位（+2）、
   仅 SOCKET 45→47 位（+2）、SELECT+SOCKET 48→50 位（+2）；`LINK_TIMEOUT(15)`/`PROVIDE_BUFFERS(31)`/`REMOVE_BUFFERS(32)`/
   `READ_MULTISHOT(49)`/`WAITID(50)`/`FUTEX_*`(51..53) 与 op58～62 仍为 0。
2. `MSG_RING` 只实现数据路径 `msg_flags=0`：`msg_flags=2`（`IORING_MSG_SEND_FD`）如实返回 `-EOPNOTSUPP`，不做文件投递、不修改目标固定表。
   WSL 6.18 对 `msg_flags=2` 实测返回 0、把 `file_index@44` 原样复制进目标 CQE `flags`（越界不校验），且随后对目标固定槽 READ 全部 `-EBADF`
   （并未真正安装文件）；本层不伪造这类「表面成功」，差异如实记录。
3. `MSG_RING` 成功时：源主 CQE `res=0`、`user_data`=源 `user_data@32`、`flags=0`；目标 CQE `res=(int32)len@24`（int32 截断，对齐 WSL 实测）、
   `user_data`=`off@8`（u64 全 64 位）、`flags=0`。自环（`fd` 指向源环自身）时按 WSL 顺序先写目标 CQE、后写源主 CQE；
   跨环时在 `io_uring_enter` 写源主 CQE 前直接向目标环 `cq_va` 用户内存写目标 CQE 并 `lx_uring_notify(目标)`。
4. 目标环 `cq_va==0`（未 mmap CQ）→ `-EFAULT`。目标 CQ 满时本层没有 overflow 队列：只对目标环 `cq_va+16` overflow 计数并丢弃该目标 CQE，
   源主 CQE 仍 `res=0`（WSL 走内核 overflow 队列、之后补投；表面读数一致，内部行为差异记为边界）。
5. `MSG_RING` 判序按 WSL 实测：`ioprio@2`/`personality@42` 非 0 → `-EINVAL`（先于 fd）→ `lx_uring_pick_file`（坏 fd/未注册固定槽 `-EBADF`）
   → `msg_flags@28`（0 通过、2 → `-EOPNOTSUPP`、其它 `-EINVAL`）→ `addr@16`/`buf_index@40`/`file_index@44` 非 0 → `-EINVAL`
   → `f->kind != LX_FD_URING` → `-LX_EBADFD(77)` → 目标 `cq_va==0` → `-EFAULT`。`buf_index`/`file_index` 与 fd 的相对判序 WSL 未单独探，按同组后于 fd 记边界。
6. 固定文件表：`IOSQE_FIXED_FILE` 经 `lx_uring_pick_file` 解析（未注册表/坏槽 → `-EBADF`）。WSL 6.18 上 `IORING_REGISTER_FILES` 注册 ring fd
   返回 -1/EBADF（两次独立探针 errno=9），所以 WSL 无法用固定槽指向目标环；本层 `REGISTER_FILES` 接受环 fd 槽，宿主用例验证固定槽指向目标环成功，记为差异。
7. `MSG_RING` SQE flags：本层统一白名单 `IOSQE_FIXED_FILE(0x1)` + `IOSQE_IO_LINK(0x4)`（接受并忽略链语义、同步逐条执行立即出 CQE），
   其它未知位（如 `0x80`）→ `-EINVAL`；WSL 6.18 实测还接受 `0x2`/`0x8`/`0x10`/`0x40`（`0x20` → `-95`），记为差异，本批不扩全局白名单。
8. `URING_CMD` 本层没有任何文件类型实现 `uring_cmd` 回调：常规文件、pipe、socket、eventfd、固定槽一律 `-EOPNOTSUPP`；
   WSL 6.18 socket 实测 `cmd_op` 0/1 回 0、2→-95、3→`-92`、4→`-22`、5..10→-95（TCP/UDP 同），本层未实现 socket `uring_cmd`，差异如实记录，不伪造 0。
9. `URING_CMD` 判序：`ioprio@2`/`personality@42` 非 0 → `-EINVAL`（先于 fd，WSL 坏 fd+`ioprio=1`/`personality=1` 实测 `-22`）
   → `lx_uring_pick_file`（坏 fd/未注册固定槽 `-EBADF`）→ `-EOPNOTSUPP`；`addr`/`off`(cmd_op)/`len`/`buf_index`/`file_index`/`uring_cmd_flags@28`
   一律忽略（WSL 对常规文件实测忽略），不读用户内存；SQE flags 同第 7 条白名单。
10. `MSG_RING`/`URING_CMD` 同步执行、立即出 CQE，本层无链路/异步完成队列；`MSG_RING` 的失败一律不发目标 CQE、不改目标环头尾；
    源/目标环的 fd 表与固定表状态在失败路径下保持不变。
11. 宿主用例覆盖 `MSG_RING` 自环/跨环字段映射、判序、错误码、固定槽指向目标环、目标 CQ 满 overflow 计数、目标环未 mmap `-EFAULT`，
    以及 `URING_CMD` 各类文件 `-EOPNOTSUPP`、prep 判序、固定槽；不新增真板/QEMU 读数。
12. 旧 `T52`/`T54 E`/`T55 H`/`T56 H`/`T57 H`/`T58 J`/`T59 H`/`T61 G`/`T63 A`/`T64 A`/`T65 A`/`T66 A`/`T67 A`/`T68 A`/`T69 A` 段 probe keep 集与计数
    在本批订正（八档各 +op40/op46 位，计数 34/37/45/48→36/39/47/50）；不改系统调用号表、不触碰 17 个用户 WIP 文件。
13. 本批按用户指示**全部做完（实现+宿主用例+八档+三门禁）后一次性跑全量 `ci_gate.py`**（含 `coverage_gate` 与 `doc-index`；
    覆盖率基线 97.60 只升不降、不改阈值、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t70` 经 `io_uring_setup`/`io_uring_enter` 入口断言；本批两个 opcode 八档全编入，段内不依赖 SELECT/SOCKET）：
1. probe 与档位：八档 `REGISTER_PROBE` 计数为 都无 36 / 仅 SELECT 39 / 仅 SOCKET 47 / SELECT+SOCKET 50；八档 op40(MSG_RING)=1、op46(URING_CMD)=1；
   旧 T52/T54 E/T55 H/T56 H/T57 H/T58 J/T59 H/T61 G/T63 A/T64 A/T65 A/T66 A/T67 A/T68 A/T69 A keep 集与计数同步订正为 36/39/47/50 并断言 op40/op46。
2. MSG_RING 跨环成功面：建 src/dst 两环（均 mmap）→ src 发 `MSG_RING(fd=dst_fd, off=0x1122334455667788, len=0x2222, rw_flags=0, user_data=0x3333)` →
   源主 CQE `res==0`、`user_data==0x3333`、`flags==0`；目标环 CQ 恰好多 1 条 CQE：`user_data==0x1122334455667788`（64 位）、`res==0x2222`、`flags==0`。
3. MSG_RING 字段映射面：`len=0x7fffffff` → 目标 `res==2147483647`；`len=0x80000000` → `res==-2147483648`；`len=0xffffffff` → `res==-1`；
   `len=0x80604050` → `res==-2141175728`；`off=0`/`off=0x777`/`off=0x1122334455667788` 目标 ud 原样；`user_data` 只影响源 CQE。
4. MSG_RING 自环顺序面：`fd=src_fd` 发一条 → 源环 CQ 依次出现两条：`#0 user_data==off, res==(int32)len, flags==0`；`#1 user_data==user_data, res==0, flags==0`。
5. MSG_RING 错误面：坏 fd 9999 → `-EBADF`；pipe / 常规文件 / memfd / eventfd → `-EBADFD(-77)` 且不发目标 CQE；
   `msg_flags=1`/`3`/`4`/`8`/`0x10`/`0x20`/`0x40`/`0x80` → `-EINVAL`；`msg_flags=2` → `-EOPNOTSUPP`（目标无 CQE）；
   `addr=1`/`buf_index=1`/`file_index=1`/`personality=1` → `-EINVAL`（目标无 CQE）。
6. MSG_RING 判序面：坏 fd + `ioprio=1` → `-EINVAL`；坏 fd + `personality=1` → `-EINVAL`；坏 fd + `msg_flags=1` → `-EBADF`；坏 fd + `addr=1` → `-EBADF`；
   坏 fd + `msg_flags=2` → `-EBADF`；pipe + `addr=1` → `-EINVAL`（prep 先于种类）。
7. MSG_RING 固定文件表与 SQE flags 面：未注册固定表时 `FIXED_FILE` → `-EBADF`；`REGISTER_FILES` 注册 `dst_fd` 后
   `MSG_RING(fd=0, flags=FIXED_FILE, off, len)` → 源 `res==0` 且目标 CQE 正确；`flags=0x80` → `-EINVAL`；`flags=IO_LINK` 接受且立即出 CQE 并投递目标 CQE。
8. MSG_RING 目标环未 mmap `-EFAULT`：建 dst 环但不 mmap CQ → `res==-EFAULT`，源环无目标 CQE。
9. MSG_RING 目标 CQ 满 overflow 面：dst 环 cq_entries=16（entries=8）连发 40 条，目标 CQ 收到前 16 条（`res=0..15`），
   源 40 条全部 `res==0`，目标 `cq_va+16` overflow 计数 == 24（40-16）。
10. URING_CMD 文件类型面：常规文件/pipe/memfd/eventfd → `-EOPNOTSUPP`；坏 fd 9999 → `-EBADF`；
    未注册固定表 `FIXED_FILE` → `-EBADF`；注册常规文件固定槽 0 后 `URING_CMD(fd=0, flags=FIXED_FILE)` → `-EOPNOTSUPP`。
11. URING_CMD 字段与判序面：`addr`/`off`(cmd_op)/`len`/`buf_index`/`file_index`/`rw_flags@28` 任意值在合法文件上仍 `-EOPNOTSUPP`；
    `ioprio=1`/`personality=1` → `-EINVAL`；坏 fd + `ioprio=1` → `-EINVAL`；坏 fd + `personality=1` → `-EINVAL`；坏 fd → `-EBADF`；
    `flags=0x80` → `-EINVAL`；`flags=IO_LINK` 接受并立即出 CQE。
12. 不回归面：T61 SOCKET/T62 SEND/RECV/T63 SENDMSG/RECVMSG/T64 ACCEPT/CONNECT/T65 SEND_ZC/T66 POLL/T67 TIMEOUT/T68 ASYNC_CANCEL/T69 BIND/LISTEN
    与既有 io_uring / socket 系统调用用例 0 failed；MSG_RING/URING_CMD 失败不泄漏 fd、不改变源/目标固定表与环状态。
13. 档位隔离面：八档 op40/op46 均为 1 且计数为 36/39/47/50（本批两个 opcode 不依赖 SELECT/SOCKET 编译开关）。
14. 反假绿——不得假成功：MSG_RING 必须把目标 CQE 真写进目标环 CQ 用户内存（断言目标 `cq_va` 头尾、CQE 内容与 `overflow`），
    不得只回 `res=0` 不投递；自环两条 CQE 顺序不得颠倒；`msg_flags=2` 不得假装成功。
15. 反假绿——不得跳过判序与不得引入告警：判序与错误码与 WSL 实测一致（`-EINVAL`/`-EBADF`/`-EBADFD`/`-EFAULT`/`-EOPNOTSUPP`）；
    八档 0 failed；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed；
    本批收尾一次性跑全量 `ci_gate.py` 须 0 failed、`coverage_gate` ≥97.60（禁 `--update`、不改阈值）、`doc-index` 通过；不改号表、不碰 17 个用户 WIP 文件。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_MSG_RING(40u)`/`LX_URING_OP_URING_CMD(46u)` 常量；
  `lx_uring_op_supported` 无条件加 op40/op46（注释改为 都无 36 / 仅 SELECT 39 / 仅 SOCKET 47 / SELECT+SOCKET 50 位）；
  顶层 SQE flags 白名单放行 MSG_RING/URING_CMD 的 `IOSQE_IO_LINK`；`lx_uring_t` 加 msg_post 状态（及 `lx_uring_clear_tables` 清理）；
  `lx_uring_exec` 加 `case LX_URING_OP_MSG_RING`（判序、`msg_flags`、目标环解析与状态设置）与 `case LX_URING_OP_URING_CMD`（prep 判序、文件解析、`-EOPNOTSUPP`）；
  `io_uring_enter` 在写主 CQE 前处理 msg_post（自环用本地 `cq_tail_local` 先写目标 CQE 再写主 CQE；跨环直接写目标环 CQ + notify + overflow 计数）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t70` 与 main 接线；旧各批 probe 计数与 keep 集订正为 36/39/47/50 并断言 op40/op46。
- 路线图 §3/§3.1/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
