# T66：io_uring 异步族核心：POLL_ADD / POLL_REMOVE（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T65 后本层 io_uring 已有 41 个同步 opcode 真实现（SOCKET+SELECT 档 41 位，无 SELECT 40 位），
但异步族最核心的 `POLL_ADD(6)`/`POLL_REMOVE(7)` 仍落 `res=-EINVAL`（probe 位为 0，T61 G 等断言把它写死为 0）。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t66_probe.c`～`t66_probe3.c`
实测补齐 `POLL_ADD(6)`/`POLL_REMOVE(7)` 的受限真实现：复用本层 ppoll 同口径就绪判定 `lx_poll_revents`，
在 `lx_uring_t` 里新增固定大小 pending poll 表（惰性扫描、无等待队列）与 MULTI 复报闩锁，
叠加 WSL 实测的字段映射、prep 闸门与判序、多-shot 与取消语义、诚实边界。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`IORING_REGISTER_PROBE`
`struct io_uring_probe` 头部 16 字节 + 每项 8 字节，`nr_args=256`，`last=62 ops_len=63`，
opcode 6/7 的 supported 位均=1，op1..op60 全为 1）：

| 用例 | WSL 6.18 实测 | 本层现状（T65） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`POLL_ADD=6`、`POLL_REMOVE=7` | WSL 头文件枚举与 probe 均确认 op6/op7 supported=1 | `res=-EINVAL`、probe 位 0 | **做成受限真实现（仅 SELECT 档编入，依赖 epoll/ppoll 就绪判定）** |
| POLL_ADD 字段布局 | `fd@4`=fd；`poll32_events@28`=poll 掩码（0/0xffff/0x8000/0x2000/0x40/0x100/0x8/0x10 均接受，无掩码校验）；`len@24`=仅允许 0 或 1(`IORING_POLL_ADD_MULTI`)，`len=2` → `-EINVAL(22)` **先于 fd**；`off@8!=0` → `-EINVAL` 先于 fd；`addr@16!=0` → `-EINVAL` 先于 fd；`buf_index@40!=0` → `-EINVAL` 先于 fd；`personality@42!=0` → `-EINVAL` 先于 fd；`ioprio@2!=0` → `-EINVAL` 先于 fd；`file_index@44` 忽略（坏 fd 仍 `-EBADF`）；`addr3@48` 忽略 | `-EINVAL` | **同：prep 闸门（ioprio/personality/buf_index/len>1/off/addr）先于 fd；file_index/addr3 忽略；fd 经 `lx_uring_pick_file`，坏 fd `-EBADF(9)`** |
| POLL_ADD SQE flags | `IOSQE_FIXED_FILE(0x1)` 接受并走固定槽；`IOSQE_IO_LINK(0x4)` 接受（链语义忽略）；`flags=0x80` → `-EINVAL` | 仅 47/48 放行 IO_LINK，其余未知位 `-EINVAL` | **同 T65 口径：6/7 也放行 FIXED_FILE\|IO_LINK（IO_LINK 语义忽略），其它未知位 `-EINVAL`；FIXED_FILE 本批不映射固定槽（边界 5，统一 `-EBADF`）** |
| POLL_ADD 就绪返回 | 空管道 `POLLIN` → 挂起无 CQE；写数据后下次 enter → CQE `res=1`；`POLLIN\|POLLOUT` 只报就绪的 `1`；写端 `POLLOUT` → `res=4`；写端只问 `POLLIN` 不报；`eventfd` 0 挂起、1 → `res=1`；socketpair 空挂起、有数据 `res=1`、`POLLIN\|POLLOUT` → `res=5`；`/dev/null`/memfd `POLLIN` → `res=1`；`POLLHUP` 只有请求位产生结果、但 **HUP/ERR 不受请求位约束恒报**（events=0 空管道关闭写端 → `res=16`；写端问 POLLIN 读端关闭 → `res=8`；管道读端 `POLLIN\|POLLHUP` 关写端 → `res=16`；socketpair 对端关 → `res=0x2019`）；坏 fd/关闭 fd → `-EBADF(9)` | 无此 opcode | **同：用 `lx_poll_revents(fd, events)`（ppoll 同口径）求值——就绪位只报请求的 IN/OUT 且 HUP/ERR 恒报；立即就绪写单条 CQE `res=revents`、`flags=0`；不就绪登记 pending 无 CQE；`revents==0` 的挂起条目在后续 enter 扫描时再求值** |
| POLL_ADD 未就绪 → 后续 enter 扫描 | 挂起后写数据，`enter(0)`（submit=0）扫描并写出 CQE `res=1`；`GETEVENTS` min=1 时阻塞到子进程 150ms 后写数据 → CQE `res=1`、enter 返 0 | 本层 enter 有 per-task wait 槽 + 时间片 `LX_RET_RETRY` 重放（T53） | **同：每次 `io_uring_enter`（普通路径与 GETEVENTS 重放路径）先扫描 pending 表写 CQE；等待阻塞复用 T53 时间片重放，重放时扫描到就绪即结束等待** |
| POLL_ADD MULTI | `len=1` 空管道挂起，写数据 enter(0) → CQE `res=1`、`flags=0x2 (IORING_CQE_F_MORE)` 且保持挂起；读空后再 enter 无 CQE；再写 → 再出 `flags=0x2`；就绪时提交 MULTI 立即出 `res=1 flags=0x2`；**保持可读时连续多次 enter(0) 不复报**（等新唤醒/消费）；关闭端点后 `res=17 flags=0x2` 仍带 F_MORE | 无 | **同：MULTI 条目首次报告后置 `reported=1` 闩锁不再重复报；扫描观察到 `revents==0` 或被监视 fd 上发生读消费（`lx_ep_edge_consume` 钩子）时清零闩锁重新 arm；mult shot CQE 恒带 `flags=0x2`，条目常驻 pending 直到 POLL_REMOVE 或被 reset** |
| POLL_REMOVE 字段与闸门 | `addr@16`=目标 user_data，`user_data@32`=本条请求的 ud，`len@24`=flags（`IORING_POLL_UPDATE_EVENTS=2`、`IORING_POLL_UPDATE_USER_DATA=4`、`MULTI=1` 位容忍）：`len=1` 单纯 MULTI 位 → `-EINVAL(22)`；`len=8` → `-EINVAL`；`len=3/2/4/6` 接受；`len&UPDATE_EVENTS==0` 且 `poll32_events@28!=0` → `-EINVAL`；`len&UPDATE_USER_DATA==0` 且 `off@8!=0` → `-EINVAL`；`buf_index=1`/`file_index=1`/`personality=1`/`ioprio!=0` → `-EINVAL`；`fd@4` 忽略（fd=0 或 `IOSQE_FIXED_FILE` 仍按 ud 查表）；`addr3@48` 忽略；`flags=0x80` → `-EINVAL`；找不到目标 ud → `-ENOENT(2)` | 无 | **同：合法掩码 `0x7` 且 `len==1` 单独拒；off/events 与 update 位配对校验；prep 字段非法 `-EINVAL`；fd/addr3/固定文件标志忽略；查不到 `-ENOENT`** |
| POLL_REMOVE 取消语义 | 对 pending 目标（ud=0x6060）提交 REMOVE → 本条 CQE `res=0`，**紧随其后**原 poll 得到 CQE `res=-125(-ECANCELED)`、`flags=0`、原 ud；再 REMOVE 同 ud → `-ENOENT`；MULTI 目标同样 `0` + `-125`（取消后移除）；已立即完成（非 pending）的目标 → `-ENOENT` | 无 | **同：无 update 位时删 pending 条目：主 CQE `res=0` + 追加 CQE `res=-125`（原 ud、flags=0；顺序主先追加后）；重复 REMOVE `-ENOENT`；MULTI 取消同样移除** |
| POLL_REMOVE 更新语义 | `len=UPDATE_EVENTS(2)` + `poll32_events=POLLOUT` → `res=0`，原 pending 条目事件改为新掩码（ud 不变）；`len=UPDATE_USER_DATA(4)` + `off=新ud` → `res=0`，后续 REMOVE 老 ud 得 `-ENOENT`、原 poll 完结时带新 ud；`len=6` 同时改两样 → `res=0`；`UPDATE_EVENTS` 带 `off!=0` → `-EINVAL` | 无 | **同：`UPDATE_EVENTS` 改条目事件掩码（允许 0），`UPDATE_USER_DATA` 改 user_data（off@8 全文 64 位），两者可同时；更新后按新 ud 检索** |
| 挂起期间关闭 fd | WSL 内核持有 file 引用：关闭被 poll 的 fd 自身不产生 CQE，pending 仍随底层对象完结 | 本层 pending 只存 fd 号 | **本层边界（§1.2 第 3 条）：扫描时 `lx_poll_revents` 判 fd 已关闭 → 完成 `res=POLLNVAL(0x20)` 并移除条目（不持有文件引用，fd 号复用会关注到新对象）** |
| 编译告警/档位 | — | 就绪判定 `lx_poll_revents` 仅在 `ARKRTOS_USE_LINUX_SELECT == 1` 档编入 | **仅 SELECT 档编入：socket/64/combo/sigio_socket/sigio_64 五档 probe 加 op6/op7（41→43 位）；default/fork/sigio 三档不变（40 位，op6/op7 提交仍单条 `-EINVAL`）** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `POLL_ADD(6)`/`POLL_REMOVE(7)` 两个 opcode，且只在 `ARKRTOS_USE_LINUX_SELECT == 1` 档编译：
   SELECT 档（socket/64/combo/sigio_socket/sigio_64）`lx_uring_op_supported` 多标 6、7（41→43 位）；
   default/fork/sigio 三档 op6/op7 仍为 0（SQE 落单条 CQE `res=-EINVAL` flags=0）。
2. **惰性扫描、无等待队列/无真异步唤醒**：pending poll 条目在 `lx_uring_enter` 进入时（普通路径与 GETEVENTS 重放路径）
   按 `lx_poll_revents`（ppoll 同口径）扫描求值；不注册内核 waitqueue，不依赖中断/事件回调主动置完成；
   `GETEVENTS` 阻塞等待沿用 T53 时间片（100ms）`LX_RET_RETRY` 重放，唤醒精度即时间片粒度（不是事件驱动即时唤醒）。
3. pending 条目不持有底层文件对象引用：条目只记 fd 号；fd 在挂起期间被关闭 → 扫描时判 `POLLNVAL(0x20)` 完成并移除；
   fd 号被复用后会关注到新对象（与 WSL 持有 file 引用的行为不同，如实登记）。
4. `lx_uring_t` 内 pending poll 表定长 `LX_URING_POLL_MAX=16`（每环），表满时 `POLL_ADD` 回 `-ENOMEM(12)`；
   WSL 无此固定上限。条目在 ring 关闭/reset 时随 `lx_uring_clear_tables` 清空；fork 不继承（对象类 fd 同既有口径）。
5. `IOSQE_FIXED_FILE` 本批不映射固定文件槽（`lx_poll_revents` 按 fd 号表求值，固定槽无 fd 号）：带该标志的 POLL_ADD 经 prep 后一律 `-EBADF(9)`；
   POLL_REMOVE 忽略该标志（按 ud 查表，与 WSL `-ENOENT` 一致）。`IOSQE_IO_LINK` 接受但忽略链语义（同 T65）。
   `IOSQE_ASYNC`/`IOSQE_IO_DRAIN`/`IOSQE_CQE_SKIP_SUCCESS` 等其它 SQE 标志仍按本层既有口径单条 `-EINVAL`（不模排链/延迟语义）。
6. 就绪位子集沿用本层 ppoll：只报 `POLLIN(0x1)`/`POLLOUT(0x4)` 与恒报的 `POLLERR(0x8)`/`POLLHUP(0x10)`（`POLLNVAL(0x20)` 仅 fd 失效）；
   `POLLRDHUP(0x2000)`/`POLLPRI(0x2)`/`POLLRDBAND`/`POLLWRBAND`/`POLLRDNORM`/`POLLWRNORM` 永不置位（WSL 会把 RDNORM/RAW 原样回显，
   socketpair 对端关闭回 `0x2019`，本层按 ppoll 口径只回子集，结果值不同属已知边界）。
7. `POLL_REMOVE` 的 `len@24` 中 `MULTI(0x1)` 位容忍但不改变既有条目的 multi 属性（WSL 同样只把 UPDATE_EVENTS/UPDATE_USER_DATA 当更新位）；
   `UPDATE_EVENTS` 与 `UPDATE_USER_DATA` 可单独或同时给出（同时时 `len=6`）。
8. `POLL_REMOVE` 同一次 enter 里对同批提交的 pending 查找按**扫描先于 SQE 执行**的顺序：本次进入开始先扫描 pending 表，
   已就绪的条目先出 CQE，随后该批 SQE 里的 `POLL_REMOVE` 查找目标会得 `-ENOENT`（WSL 内核由唤醒与提交时序竞争决定，本层给定确定顺序）。
9. MULTI 复报闩锁：首次报告（含提交时就绪立即报告）后不复报，直到扫描观察到 `revents==0`，或被监视 fd 上发生读消费
   （复用 `lx_ep_edge_consume(idx)` 钩子清闩锁）；写方向消费（POLLOUT 变就绪/可写）不单独挂钩子，靠扫描观察重新 arm。
   MULTI 取消时与普通条目一样移除并发 `-ECANCELED` CQE；MULTI CQE 恒带 `IORING_CQE_F_MORE(0x2)`（WSL 连关闭端点后的 HUP 完成也带 0x2）。
10. `POLL_ADD` 的 `poll32_events@28` 只取低 16 位作为 poll 掩码（WSL 接受任意 32 位值、无掩码校验；高 16 位本层忽略）；
    `POLL_ADD` 的 `addr@16`/`off@8`/`buf_index@40` 任一非 0 在 prep 先于 fd 回 `-EINVAL`（对应 WSL 实测），`file_index@44`/`addr3@48`/`len==0` 的 `rw_flags` 忽略。
11. 取消追加 CQE：`POLL_REMOVE` 主 CQE 之后追加的原 poll 取消 CQE 与 T65 一样做 CQ 满/溢出检查（满则只计 overflow 不写出）；
    每次写 CQE 后照旧 `lx_uring_notify(oi)` 通知注册 eventfd；追加 CQE 的 user_data 是**被取消条目的原 ud**（本层 `lx_uring_t` 扩展追加 CQE 的 ud/flags 字段），不是本条请求的 ud。
12. 旧 `T54 E`/`T55 H`/`T56 H`/`T57 H`/`T58 J`/`T61 G` 段 probe keep 集与 `T61 G` 的 op6 断言在本批订正（SELECT 档加 6、7 位），
    `T63 A`/`T64 A`/`T65 A` 计数同步由 41/40 订正为 43/40；不改系统调用号表、不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量
    `ci_gate`/`coverage_gate`（留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t66` 经 `io_uring_setup`/`io_uring_enter` 入口断言，仅 SELECT 档编入；非 SELECT 档走 `t_t66_off`）：
1. probe 与档位：SELECT 档 `REGISTER_PROBE` op6(POLL_ADD)=1、op7(POLL_REMOVE)=1，probe 共 43 位为 1（含 SELECT 的 op29 与 op6/op7）；
   非 SELECT 档共 40 位为 1 且 op6/op7=0（提交 op6/op7 得单条 CQE `res=-EINVAL` flags=0，不产生 pending/CQE）；`T54 E`/`T55 H`/`T56 H`/`T57 H`/`T58 J`/`T61 G`
   keep 集与 `T63 A`/`T64 A`/`T65 A` 计数同步订正为 43/40。
2. POLL_ADD 立即就绪面：新建管道（空）+ `POLL_ADD(fd=读端, events=POLLIN)` 挂起（提交 1 条、CQ 无新 CQE、enter 返 1）；
   向写端写 1 字节后 `enter(submit=0)` → CQ 出 1 条 CQE `res==1`、`flags==0`、`user_data` 一致；
   另一读端 `POLL_OUT` 就绪面：写端 `POLL_ADD(events=POLLOUT)` → 立即 CQE `res==4`、`flags==0`；
   `POLL_ADD(events=POLLIN|POLLOUT)` 读端有数据 → `res==1`（不报未就绪的 OUT）；eventfd 0 挂起、写 1 后扫描 → `res==1`；
   空管道 `POLL_ADD` 后关闭写端再 enter → `res==16`（HUP）；写端问 POLLIN + 关读端 → `res==8`（ERR）。
3. POLL_ADD 读/写/标准对象：`/dev/null` 或 memfd 上 `POLL_ADD(POLLIN)` → 立即 `res==1`；eventfd/timerfd 等按 ppoll 同口径；
   空管道挂起 + 子任务/同任务第二次 `enter` 扫描：管道写入后再 enter 才完成，未写入时重复 enter(0) 不出 CQE。
4. POLL_ADD prep 闸门与判序（坏 fd=999）：`len=2` → `-EINVAL`；`off=1` → `-EINVAL`；`addr=0x1000` → `-EINVAL`；
   `buf_index=1` → `-EINVAL`；`personality=1` → `-EINVAL`；`ioprio=0xdead` → `-EINVAL`（均先于 fd，不得回 `-EBADF`）；
   纯 `POLL_ADD POLLIN` 坏 fd → `-EBADF`；坏 fd + `file_index=1`/`addr3=1`/`IOSQE_IO_LINK` → `-EBADF`（忽略）；`flags=0x80` → `-EINVAL`；
   `IOSQE_FIXED_FILE` 坏 fd → `-EBADF`，`IOSQE_FIXED_FILE` 有效普通 fd 亦按边界 5 回 `-EBADF`（不静默按普通 fd 轮询）。
5. POLL_REMOVE 字段闸门与判序：`flags=0x80`（SQE flags）→ `-EINVAL`；`len=1`（仅 MULTI 位）→ `-EINVAL`；`len=8` → `-EINVAL`；
   `len=0 + off=1` → `-EINVAL`；`len=0 + poll32_events=1` → `-EINVAL`；`len=UPDATE_EVENTS + off=1` → `-EINVAL`；
   `buf_index=1` → `-EINVAL`；`file_index=1` → `-EINVAL`；`personality=1` → `-EINVAL`；`ioprio=0xdead` → `-EINVAL`；
   合法字段但目标 ud 不存在 → `-ENOENT`（`fd=0`、`IOSQE_FIXED_FILE`、`addr3=1` 均忽略，仍 `-ENOENT`）。
6. POLL_REMOVE 取消面：pending poll（ud=0x6060，空管道 POLLIN）后 `POLL_REMOVE(addr=0x6060, len=0)` → 两条 CQE：
   第 1 条 `res==0`、`flags==0`、ud=本条请求 ud；第 2 条 `res==-125`、`flags==0`、ud=0x6060（原 ud）；同批再 `POLL_REMOVE(0x6060)` → `-ENOENT`；
   已立即完成的 poll（非 pending）再 REMOVE → `-ENOENT`；MULTI pending 取消同样 `0` + `-125` 且之后不再复报。
7. POLL_REMOVE 更新面：pending poll（ud=0x7000，管道读端 POLLIN）→ `POLL_REMOVE(len=UPDATE_EVENTS, poll32_events=POLLOUT)` → `res==0` 且原条目仍在；
   写数据后不完成（改看 POLLOUT 未就绪），`POLL_REMOVE(len=UPDATE_USER_DATA, off=0x7002)` → `res==0`，老 ud `POLL_REMOVE` → `-ENOENT`，
   关闭写端后扫描原 poll 得 CQE `res==16`、`user_data==0x7002`；`len=6`（两 update 位）同时改事件与 ud → `res==0` 且两者都生效；
   `UPDATE_EVENTS` 置 0 事件仍可在 HUP 时完成 `res==16`。
8. MULTI 面：空管道 `POLL_ADD(len=1, POLLIN, ud=0x6050)` 挂起无 CQE；写数据 enter(0) → CQE `res==1`、`flags==0x2 (F_MORE)`、ud 一致且条目仍在；
   不读、重复 enter(0) 无新 CQE（闩锁不复报）；读空（消费钩子清闩锁）后再写数据 enter(0) → 再出 `flags==0x2` CQE；
   就绪管道提交 MULTI → 立即 CQE `res==1 flags==0x2`；关闭写端 → 扫描 CQE `res==17`（IN|HUP）`flags==0x2`；取消后不再有 CQE。
9. GETEVENTS 等待重放：挂起 poll 后 `enter(0, GETEVENTS, min_complete=1)` 进入等待（无重放端口时按既有口径），
   另一任务在本任务阻塞时间片内写入管道 → 重放扫描到 pending 就绪 → CQE `res==1` 且 enter 返回（0/提交数按既有 T53 口径），
   等待槽清空、信号掩码恢复；无数据时不被误报完成（无假 CQE）。
10. 追加 CQE 与 CQ 满/通知：`POLL_REMOVE` 取消时主 CQE 与追加 `-ECANCELED` CQE 都走 CQ 满/溢出检查（CQ 只留 1 槽：主 CQE 写出、追加 CQE 只计 overflow+1 且不越界）；普通 opcode 仍只写单条 CQE flags=0；
    注册 eventfd 时每次 CQE 写出后 eventfd 计数增加（至少 1）。
11. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；`linux_abi_gate` 14 passed / 0 failed；
    `warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
12. 不得假就绪/假挂起：空管道 `POLL_ADD(POLLIN)` 提交后不得立刻写 CQE（CQ 条数不变）；写数据后 enter(0) 必须写出真 `res==1`；
    未写数据时重复 enter 不得凭空出 CQE；`POLL_ADD` 立即 `res==4` 必须对应写端可写（不是胡乱回 4）。
13. 不得把 HUP/ERR 裁掉：空管道 `POLL_ADD` 关写端后必须回 `res==16`（POLLHUP 不受请求位约束）；写端问 POLLIN + 关读端必须回 `res==8`（POLLERR）。
14. 不得跳 prep 或颠倒判序：坏 fd + `len=2`/`off=1`/`addr!=0`/`buf_index=1`/`personality=1`/`ioprio!=0` 必须回 `-EINVAL`（不是 `-EBADF`）；
    纯坏 fd 必须 `-EBADF`；`POLL_REMOVE` 纯 MULTI 位 `len=1` 必须 `-EINVAL`，`len=8` 必须 `-EINVAL`；update 位与 off/events 不配对必须 `-EINVAL`。
15. 不得假取消：`POLL_REMOVE(len=0)` 命中 pending 必须同时产生主 `res==0` 与原 ud `res==-125` 两条 CQE（顺序主先追加后），
    且之后该条目不再产生任何 CQE；目标不存在必须 `-ENOENT`（不得静默回 0）；`POLL_REMOVE` 更新不得产出 `-ENOENT` 或删条目。
16. 不得把更新字段接错位：`UPDATE_EVENTS` 改的是事件掩码（写数据后按新掩码求值）、`UPDATE_USER_DATA` 改的是 user_data（之后原 poll CQE 带新 ud、
    按老 ud 找不到）；`len=6` 两者都改。
17. 不得假 MULTI：MULTI 就绪 CQE 必须带 `flags==0x2 (F_MORE)`（不能 flags=0）；保持可读时重复 enter 不得重复出 CQE（闩锁生效）；
    取消后不得继续出 CQE；非 MULTI CQE 必须 `flags==0`。
18. 不得破坏 GETEVENTS 重放与既有等待：挂起 poll 等待期间不得提前返回/不得写假 CQE；重放扫描只读 pending 不以写入覆盖 `sq_head`；
    既有 `T53` 等待（无 pending）断言 0 failed。
19. 不得在非 SELECT 档露出 op6/op7 或引入编译告警：default 档 probe op6=op7=0、提交 op6/op7 得单条 `-EINVAL` flags=0；
    `warn_gate` OK；不改系统调用号表、不碰 17 个 WIP 文件。
20. 不得改红既有断言：`t_t52`～`t_t65` 既有断言 0 failed；既有 probe keep 集订正为 43/40 不得破坏其余位断言。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_POLL_ADD(6)`/`LX_URING_OP_POLL_REMOVE(7)` 与
  `LX_URING_POLL_ADD_MULTI(1)`/`LX_URING_POLL_UPDATE_EVENTS(2)`/`LX_URING_POLL_UPDATE_USER_DATA(4)`/`LX_URING_POLL_MAX(16)` 常量；
  `lx_uring_t` 新增 pending poll 表（used/multi/reported/fd/events/user_data）与追加 CQE 的 ud/flags 字段（T65 通知 CQE 同机制扩展）；
  `lx_uring_op_supported`（SELECT 档加 op6/op7，41→43 位）；`lx_uring_exec` 的 `POLL_ADD`/`POLL_REMOVE` case（prep/判序/`lx_poll_revents`/登记/取消/更新）；
  `lx_uring_enter` 普通路径与 GETEVENTS 重放路径的 pending 扫描（`lx_uring_poll_scan`）、无 CQE 哨兵跳过、追加 CQE；
  `lx_ep_edge_consume` 一并清 MULTI 闩锁（`lx_uring_poll_consume`）；`lx_uring_clear_tables` 清 pending 表与新增字段；`LX_ECANCELED` 宏提前到 errno 区。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t66`（SELECT 档）与 `t_t66_off`（非 SELECT 档）、main 接线、
  probe keep 集与 `T61 G`/`T63 A`/`T64 A`/`T65 A` 计数订正为 43/40。
- 路线图 §3/§3.1/§3.2/§3.4/§4/§7 与 `docs/已知限制.md` 回填。
