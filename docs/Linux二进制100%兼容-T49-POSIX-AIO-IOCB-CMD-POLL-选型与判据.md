# T49：POSIX AIO `IOCB_CMD_POLL` 受限真实现（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T44/T45/T47/T48 把 POSIX AIO 的 PREAD/PWRITE/PREADV/PWRITEV/FSYNC 逐步做成了
受限真实现，但 `IOCB_CMD_POLL`（opcode 5）仍在提交期白名单外直接 `-EINVAL`
（T44 口径）。本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）
实测，把 `IOCB_CMD_POLL` 做成受限真实现：提交期字段校验与判序对齐 Linux，
就绪查询与本层已有对象就绪判定同源，未就绪的请求记入上下文 pending 表由
`io_getevents` 扫描产出完成事件（不阻塞、无等待队列），`io_cancel` 可取消
pending 的 poll 请求。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

WSL 6.18 实测读数（探针 `t49_probe1.c`～`t49_probe6.c`，LP64，用户 `xw`；
AIO 三号自己包 syscall；`IOCB_CMD_POLL` 的 `aio_buf` 是关注掩码，
`aio_nbytes`/`aio_offset`/`aio_rw_flags` 必须为 0）：

| 用例 | WSL 6.18 实测 | 本层现状 | 本批判定 |
|------|---------------|---------|---------|
| POLL + `aio_reserved2=1`（即使 fildes=999） | 提交期 `-EINVAL` | 提交期校验已有 | **保持（reserved2 最先）** |
| POLL + 坏 fildes 999（即使 `aio_nbytes=1`） | 提交期 `-EBADF` | 提交期校验已有 | **保持（fildes 先于字段）** |
| 好 fd + `aio_nbytes=1` | 提交期 `-EINVAL` | — | **做成真实现** |
| 好 fd + `aio_offset=1` | 提交期 `-EINVAL` | — | 同 |
| 好 fd + `aio_rw_flags=1` | 提交期 `-EINVAL` | — | 同 |
| POLL + `aio_flags=0x80`（未知位） | 接受（忽略） | T44 已订正为忽略 | **保持** |
| POLL + `IOCB_FLAG_RESFD` + 合法 eventfd（立即完成） | 接受；事件入环后 eventfd 计数 +1 | T44 已做 | **保持** |
| POLL + `RESFD` + 坏 resfd 999 | 提交期 `-EBADF` | T44 已做 | **保持** |
| POLL + `RESFD` + 非 eventfd（管道 fd） | 提交期 `-EINVAL` | T44 已做 | **保持** |
| POLL + `aio_buf`（掩码）任意位/0/0xffff | 接受，不校验位合法性 | — | **同（低 16 位有效）** |
| `aio_buf` 掩码 0 于 memfd/普通文件 | 不产生完成（pending） | — | **做成真实现** |
| memfd/普通文件 mask=IN\|OUT | 立即完成 `res=0x5`（mask=0xffff → `0x145`，含 RDNORM/WRNORM） | — | **`0x5`（子集，见边界 2）** |
| 目录 fd mask=0xffff | 立即完成 `res=0x145` | — | **`0x5`（子集）** |
| 管道读端有数据 mask=IN | 立即完成 `res=0x1` | — | **同** |
| 管道读端有数据 mask=OUT / mask=0 | 不产生完成（pending） | — | **同** |
| 管道读端有数据 mask=0xffff | `res=0x41`（IN\|RDNORM） | — | **`0x1`（子集）** |
| 管道写端有空间 mask=OUT | 立即完成 `res=0x4` | — | **同** |
| 管道写端有空间 mask=IN / mask=0 | 不产生完成（pending） | — | **同** |
| 管道读端无数据且写者全关（HUP）mask=IN / 0xffff | 立即完成 `res=0x10`（仅 HUP，不置 IN） | — | **同** |
| 管道读端无数据且写者全关（HUP）mask=0 | 立即完成 `res=0x10`（HUP 不受掩码过滤） | — | **同** |
| 管道写端读者全关（ERR）mask=OUT / 0xffff | 立即完成 `res=0xc`（OUT\|ERR）/ `0x10c` | — | **`0xc` / `0xc`（子集）** |
| 管道写端读者全关（ERR）mask=0 | 立即完成 `res=0x8`（ERR 不受掩码过滤） | — | **同** |
| pipe/socket 有数据但只请求 ERR | 不产生完成（pending） | — | **同** |
| socketpair STREAM 读端有数据/写端有空间 mask=0xffff | `res=0x345` / `0x304`；mask=IN 读端有数据 → `0x1` | — | **`0x1`/`0x4`（子集）** |
| socketpair 空 mask=IN | 不产生完成（pending） | — | **同** |
| eventfd 空 mask=IN / mask=0xffff | 无完成（pending）/ 立即完成 `res=0x4` | — | **同** |
| eventfd 计数>0 mask=IN / 0xffff | 立即完成 `res=0x1` / `0x5` | — | **同** |
| timerfd 未到期 mask=IN / 已到期 0xffff | pending / `res=0x1` | — | **同** |
| signalfd 无 pending mask=IN / 有 pending 0xffff | pending / `res=0x1` | — | **同** |
| epoll 空 / inotify 空 / socket 空 mask=IN | pending（不完成） | — | **同** |
| 未就绪：submit 返回值 | `io_submit` 回 `1`（已接受） | — | **同** |
| 未就绪：`io_getevents(0,1)` 立刻 | 回 `0`（不阻塞），fd 就绪后才取到 | — | **同（扫描式）** |
| pending 唤醒：pipe-rd mask=IN/0xffff 写入后 | `res=0x41`（未按请求掩码过滤）/ `0x41` | — | **按请求过滤 → `0x1`（边界 3）** |
| pending 唤醒：pipe-rd mask=OUT 写入后 | 仍不完成（唤醒需与请求位有交集） | — | **同（过滤后仍 0）** |
| pending 唤醒：pipe-wr 满后腾空间 mask=OUT/0xffff | `res=0x104`（OUT\|WRNORM，未过滤） | — | **`0x4`（过滤 + 子集）** |
| pending 唤醒：eventfd mask=IN 写入后 | `res=0x1` | — | **同** |
| pending 唤醒：socketpair 读端 mask=IN 写入后 | `res=0xc3`（唤醒 key 掩码） | — | **`0x1`（过滤 + 子集）** |
| pending 唤醒：timerfd mask=IN 到期后 | `res=0x1` | — | **同** |
| pending 唤醒：signalfd mask=IN 发信号后 20ms | 探针未取到完成（不依赖此路径） | — | **本层扫描会就绪（边界 3）** |
| pending 唤醒：pipe-rd mask=IN/0 关闭写者（HUP） | 不完成（Linux 唤醒怪癖） | — | **本层扫描会报 HUP（边界 3）** |
| 提交后 pending 期间 fd 被关闭 | —（未实测） | — | **`res=POLLNVAL(0x20)`** |
| `io_cancel` 取消 pending poll | 回 `-1 errno=115`（`-EINPROGRESS`）；之后 fd 就绪仍出一条完成事件（res 不稳定，一次 `0x0`）；二次 cancel 回 `-EINVAL` | 本层一律 `-EINVAL` | **本层确定性取消：回 0 + `res=-ECANCELED` 事件（边界 6）** |
| pending 时 `io_getevents(min=1, timeout=100ms)` | 阻塞 100ms 后回 `0` | 本层不阻塞 | **保持不阻塞（边界 1）** |
| PREAD/PWRITE/FSYNC/NOOP/未知 opcode | T44/T45/T47/T48 已做 | 已做 | **保持** |

设计要点：
- **提交期判序**沿用现有 `lx_io_submit` 链（`aio_reserved2` → 宽度/size_t
  溢出 → `aio_fildes` → `RESFD` 的 `aio_resfd` → opcode 白名单 → `lx_aio_precheck`），
  白名单加入 `LX_IOCB_CMD_POLL(5)`；`lx_aio_precheck` 在 FSYNC 分支前加 POLL
  分支：`aio_nbytes`/`aio_offset`/`aio_rw_flags` 任一非零 → `-EINVAL`；不做
  读写访问模式检查；对象能力表（`lx_aio_poll_kind_ok`）：
  - 全档支持：`FILE` / `MEMFD` / `DIR` / `CONSOLE`（含无别名标准流 0/1/2）/
    `PIPE_R` / `PIPE_W` / `SOCKPAIR` / `MQ` / `PIDFD` / `INOTIFY`；
  - `ARKRTOS_USE_LINUX_SELECT == 1` 档追加：`EVENTFD` / `TIMERFD` /
    `SIGNALFD` / `EPOLL`；
  - `ARKRTOS_USE_LINUX_SOCKET == 1` 档追加：`SOCKET`（`lx_sock_net_ready`）；
  - 其余（`URING` / `SECMEM` / `BPF_MAP` / `BPF_PROG` / `PERF` / `LANDLOCK`）
    → 提交期 `-EINVAL`（本层无其 poll 就绪判定，不假装可轮询）。
- **掩码常量**：AIO 段自带子集常量 `LX_AIO_POLLIN/POLLOUT/POLLERR/POLLHUP/POLLNVAL`
  （与 ppoll 同值同子集；`aio_buf` 取低 16 位）。
- **就绪扫描** `lx_aio_poll_revents(fd, mask)`：先算对象原始掩码 raw，再按
  `rev = raw & (mask | ERR | HUP | NVAL)` 过滤（ERR/HUP/NVAL 不受请求掩码
  约束，对齐实测）。raw 计算：
  - `FILE`/`MEMFD`/`DIR`/`CONSOLE`：`IN|OUT`；无别名标准流：fd0 → `IN`、
    fd1/2 → `OUT`；
  - `PIPE_R`：有数据 `IN`；写者全关 `HUP`（无数据时只有 HUP，不置 IN，对齐
    Linux `pipe_poll` 实测）；
  - `PIPE_W`：读者全关 → `OUT|ERR`；否则有空间 → `OUT`；
  - `SOCKPAIR`：`IN` 取 `lx_sp_rd_ready`、`OUT` 取 `lx_sp_wr_ready`（两者
    从 SELECT 守卫移出，全档可复用）；不置 HUP/RDHUP/ERR；
  - `MQ`：有消息 `IN`、未满 `OUT`；`INOTIFY`：队列非空 `IN`；
    `PIDFD`：目标退出 `IN`；
  - SELECT 档：`EVENTFD`（计数>0 `IN`、未饱和 `OUT`）、`TIMERFD`（更新后
    ticks>0 `IN`）、`SIGNALFD`（`pending ∩ mask` 非空 `IN`）、`EPOLL`
    （`lx_ep_any_ready` `IN`）；
  - SOCKET 档：`lx_sock_net_ready` 分别判 `IN`/`OUT`；
  - fd 在 pending 期间被关闭/失效：`POLLNVAL`。
- **立即完成**：提交时 `rev != 0` → 压事件（`res=rev`、`data=aio_data`、
  `obj=iocb 指针`、`res2=0`），`RESFD` 通知 eventfd 计数 +1。
- **pending 表**：上下文结构新增 `lx_aio_pend_t pend[LX_AIO_RING_MAX]`
  （每槽 used/fd/mask/data/obj/resfd_oi）；`rev == 0` 时登记 pending，提交
  仍计 1 条。在飞总量 = 环内事件数 + pending 数 ≤ `LX_AIO_RING_MAX`，达到
  上限时短提交（`break`）。
- **`io_getevents`**：先从环取（原有逻辑），取之前先扫 pending：就绪的按槽序
  压入环尾、释放槽、`RESFD` 通知；仍**不阻塞**（`min_nr` 不够回实际条数，
  `timeout`/`usig` 只做形状校验）。
- **`io_cancel`**：在 pending 表里按 `obj == uiocb` 查匹配项：找到则把
  `{data, obj, res=-ECANCELED(125), res2=0}` 拷贝到 `ures`、删槽、回 0；
  拷贝失败 `-EFAULT` 且保留槽；未匹配回 `-EINVAL`。
- **清理**：`io_setup` 初始化新上下文时清 pending；`lx_proc_zero`（换镜像
  /reset）清 pending；`io_destroy` 置 `used=0`。

### 1.2 诚实边界

1. **惰性扫描模型，无等待队列**：pending 请求只在 `io_getevents` 扫描时被
   判就绪并产出完成事件；没有内核回调/异步引擎，也没有「有事件就唤醒阻塞
   的 getevents」；`io_getevents` 仍不阻塞（`min_nr` 未满足即回实际条数，
   `timeout` 不等待），与 T9/T47 既有边界一致。
2. **掩码子集**：只置 `POLLIN`/`POLLOUT`/`POLLERR`/`POLLHUP`/`POLLNVAL`；
   不置 `POLLRDNORM(0x40)`/`POLLWRNORM(0x100)`/`POLLRDHUP(0x2000)`/
   `POLLPRI`/`POLLRDBAND`/`POLLWRBAND`（与 ppoll 同一子集边界）。因此
   `mask=0xffff` 时 `res` 比 Linux 小（例：管道读有数据 `0x1` 对 Linux
   `0x41`，socketpair `0x5` 对 Linux `0x345`）。
3. **pending 就绪口径与 Linux 唤醒路径不同**：本层 pending 扫描与立即完成
   用同一过滤口径 `raw & (mask | ERR | HUP | NVAL)`；Linux 唤醒路径实测
   不按请求掩码过滤且带驱动 wake-key 怪癖（pipe-rd mask=IN 唤醒得 `0x41`、
   eventfd 得 `0x1`、socketpair 得 `0xc3`；mask=OUT 时写管道不唤醒；HUP
   不唤醒 mask=IN 的 pending；signalfd 探针 20ms 内未观察到唤醒）。本层
   对 pending 的 HUP/ERR 会就绪（比 Linux 更及时），是如实的可观察差异。
4. **管道 HUP 口径按 Linux AIO poll 实测**：读端无数据且写者全关只报
   `POLLHUP` 不置 `POLLIN`（`res=0x10`）；本层 ppoll 的
   `lx_sel_rd_ready` 仍把「writers==0」算可读（旧行为与旧断言不改），
   AIO POLL 的 raw 单独按 `count > 0` 置 IN。
5. **socketpair 不报 HUP/RDHUP/ERR**：只按 `lx_sp_rd_ready`/`lx_sp_wr_ready`
   置 `IN`/`OUT`，与 ppoll 现有口径一致；半关闭高 bit 不在本层。
6. **`io_cancel` 与 Linux 可观察差异**：WSL 6.18 对 pending poll 的
   `io_cancel` 回 `-EINPROGRESS(115)`，且取消后 fd 就绪仍产出完成事件
   （res 不稳定）；本层 pending 是内核同步表项，可直接删除，故匹配时回 0
   并写 `res=-ECANCELED(125)` 事件，确定性且不造假。
7. **RESFD 时机与引用**：pending 的 eventfd 通知发生在 `io_getevents` 扫描
   产出事件时（Linux 在异步完成时立即通知、不必调用 getevents）；pending
   只存 eventfd 对象下标不额外持引用（沿用 T44 边界，复用槽位时通知可能
   落到新对象）。
8. **对象支持范围**：全档支持 FILE/MEMFD/DIR/CONSOLE/PIPE_R/PIPE_W/
   SOCKPAIR/MQ/PIDFD/INOTIFY；SELECT 档追加 EVENTFD/TIMERFD/SIGNALFD/EPOLL；
   SOCKET 档追加 SOCKET；URING/SECMEM/BPF_MAP/BPF_PROG/PERF/LANDLOCK 提交期
   `-EINVAL`（未实现 poll 判定，不假装可轮询）。
9. **bpf/perf 未在 WSL 实测**（权限受限，同 T48 说明），其 poll 语义未核对，
   归入不支持（提交期 `-EINVAL`）。
10. **改动范围**：不改号表、不触碰 17 个用户 WIP 文件、不改 ppoll/epoll
    既有实现（仅把 `lx_sp_rd_ready`/`lx_sp_wr_ready` 从 SELECT 守卫移出，
    以便全档复用）；本批按用户指示不跑全量 `ci_gate`/覆盖率（留长期目标
    收尾统一跑），只跑八档宿主 + 三门禁。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - `lx_sp_rd_ready` / `lx_sp_wr_ready`（约 5429–5476）：去掉外层 SELECT
    守卫，全档编译；
  - AIO 段（约 30140 起）：新增 `LX_ECANCELED(125)` 与 `LX_AIO_POLL*` 常量；
    新增 `lx_aio_pend_t` 并在 `lx_aio_ctx_t` 内加入
    `pend[LX_AIO_RING_MAX]`；新增 `lx_aio_poll_kind_ok`、
    `lx_aio_poll_revents`、`lx_aio_pend_count`、`lx_aio_pend_scan`；
  - `lx_aio_precheck`（约 30382）：最前面加 POLL 分支（字段 + 对象能力）；
  - `lx_io_submit`（约 31258）：白名单加 POLL、容量判改「环内 + pending」、
    POLL 走立即完成或登记 pending；
  - `lx_io_getevents`（约 31420）：取事件前先 `lx_aio_pend_scan`；
  - `lx_io_cancel`（约 31394）：按 `obj == uiocb` 取消 pending；
  - `lx_io_setup`（约 31218）与 `lx_proc_zero` reset 段（约 38528）：
    清 pending 表。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t49`（提交期判序 /
  立即就绪 / pending 扫描 / RESFD / cancel / 容量与清理 / SELECT 档对象），
  在 `t_t48(&c);` 后接线；订正 2 处旧断言（见 §2.3）。

## 2. 判据

### 2.1 正向判据（全部要有宿主断言）

1. 提交期校验（POLL）：`aio_nbytes=1` / `aio_offset=1` / `aio_rw_flags=1`
   → 提交期 `-EINVAL` 且不压事件；`aio_reserved2=1` + 坏 fd 999 →
   `-EINVAL`（reserved2 先于 fildes）；坏 fd 999 + `aio_nbytes=1` →
   `-EBADF`（fildes 先于字段）；`RESFD` + 坏 resfd 999 → `-EBADF`；
   `RESFD` + 非 eventfd（管道 fd）→ `-EINVAL`；不支持对象（io_uring fd）→
   `-EINVAL`。
2. 立即就绪（memfd）：`POLLIN|POLLOUT` → submit 1 条、getevents 1 条、
   `res=0x5`、`data` 与 `obj`（iocb 指针）正确；`POLLIN` → `res=0x1`；
   `mask=0` → 无完成（pending，getevents 回 0）。
3. 管道读端：空 + `POLLIN` → pending（getevents 0）；写 1 字节后 getevents
   取到 1 条 `res=0x1`，再取回 0；有数据 + `POLLOUT` → pending；有数据 +
   `0xffff` → `res=0x1`；无数据且写者全关 + `POLLIN` → `res=0x10`；
   同状态 + `mask=0` → `res=0x10`。
4. 管道写端：有空间 + `POLLOUT` → `res=0x4`；有空间 + `POLLIN` → pending；
   读者全关 + `POLLOUT` → `res=0xc`；读者全关 + `mask=0` → `res=0x8`。
5. socketpair（STREAM）：空 + `POLLIN` → pending；写数据后 pending 就绪
   `res=0x1`；有数据/有空间 + `POLLIN|POLLOUT` → `res=0x5`。
6. SELECT 档对象：eventfd 空 + `POLLIN` pending → 写入后 `res=0x1`；
   eventfd 空 + `0xffff` → `res=0x4`；写入后 + `0xffff` → `res=0x5`；
   timerfd 未到期 + `POLLIN` pending → 推进时钟到期后 `res=0x1`；
   signalfd 无 pending + `POLLIN` pending → kill 后 `res=0x1`；epoll 空 +
   `POLLIN` pending（getevents 0）；timerfd 已到期/eventfd 就绪/signalfd 有
   pending 的立即完成 `res` 与上表一致。
7. pending 过滤与状态：pipe-rd pending `mask=POLLOUT` 后写数据仍不完成；
   多个 pending 按登记顺序产出；pending 期间关闭该 fd → `res=0x20`
   （`POLLNVAL`）；pending 事件消费完后再次 getevents 回 0（槽已释放）。
8. RESFD（SELECT 档）：memfd `POLLIN|RESFD` → 提交即 eventfd 计数 +1 且
   事件 `res=0x1`；pipe-rd 空 `POLLIN|RESFD` → 提交后读 eventfd 为 `-EAGAIN`；
   写 pipe 后 `io_getevents` 取到 `res=0x1` 且 eventfd 计数 +1。
9. `io_cancel`：pending pipe POLL 取消 → 回 0，`ures` 事件 `res=-125`、
   `data`/`obj` 正确；随后 getevents 回 0、写 pipe 后仍回 0；再次取消同一
   iocb → `-EINVAL`；取消已同步完成或未匹配的 iocb → `-EINVAL`；坏 ctx →
   `-EINVAL`；空指针 → `-EFAULT`。
10. 容量与清理：同一 pipe fd 重复提交 8 条 pending 填满 → 第 9 条短提交回
    0；`io_cancel` 取消 1 条后可再提交 1 条；`io_destroy` 后新 `io_setup`
    上下文可用；`fresh(c)`（reset）后无残留 pending。
11. 不回退：PREAD/PWRITE/FSYNC/NOOP/未知 opcode 与 T9/T44/T45/T47/T48
    既有断言全部通过；八档宿主（default/socket/64/fork/组合/sigio/
    sigio_socket/sigio_64）0 failed；组合与 SIGIO 档只允许 62 条
    `ARKRTOS_IMAGE_SIGN_KEY redefined` 噪音；`linux_abi_gate` 14 passed、
    `warn_gate` 322 TU 零告警、`icount_stack_gate` 10 passed。

### 2.2 反假绿判据（防「只把 -EINVAL 换成 submit 成功」）

1. 如果 POLL 未进 opcode 白名单：判据 1/2 的 submit 返回值必红。
2. 如果提交期字段校验漏判或判序颠倒：判据 1 的 `-EINVAL`/`-EBADF` 对调或
   变成提交成功必红。
3. 如果只看 fd 是否存在就直接 `res=0xffffffff` 之类的常量：判据 2/3/4 的
   各掩码 `res` 必红。
4. 如果立即完成不按 `mask | ERR | HUP | NVAL` 过滤：`memfd mask=0`、
   管道读 `POLLOUT`、管道写 `POLLIN` 若产出完成必红；反过来若把 HUP/ERR
   也过滤，判据 3 `mask=0 → 0x10` 与判据 4 `mask=0 → 0x8` 必红。
5. 如果管道读端 HUP 沿用 `lx_sel_rd_ready` 的「writers==0 算可读」：判据 3
   无数据写者全关 + `POLLIN` 会得 `0x11` 而非 `0x10` 必红。
6. 如果 pending 不在提交时记录状态、只判一次：判据 3 空管道写后取到 `0x1`、
   判据 5/6 的 pending 就绪必红。
7. 如果 pending 扫描不清槽：判据 3/5/6 的第二次 getevents 仍回 1 必红；
   如果 cancel 后仍能产出事件，判据 9 必红。
8. 如果 pending 表不分上下文或容量不计数：判据 10 的满 8 短提交与
   destroy/reset 后可用必红。
9. 如果 RESFD 在 pending 未就绪前通知（或永远不通知）：判据 8 的提交后
   `-EAGAIN` 或扫描后计数 +1 必红。
10. 如果对象能力表放行不支持对象：判据 1 的 io_uring fd → 提交期 `-EINVAL`
    会变成 submit 成功或 pending 必红。
11. 判据必须走真实系统调用入口（`io_setup`/`io_submit`/`io_getevents`/
    `io_cancel`/`io_destroy` 与 `pipe2`/`memfd_create`/`eventfd2`/
    `timerfd_create`/`signalfd4`/`epoll_create1`/`io_uring_setup`），不得
    只调内部 helper；扫描用到的对象分支须全部被宿主用例覆盖。
12. 三门禁（`linux_abi_gate`、`warn_gate`、`icount_stack_gate`）全绿；本批
    不跑全量 `ci_gate`/覆盖率（按用户指示留长期目标收尾统一跑）。

### 2.3 旧断言按 Linux 对齐订正（必须记录）

1. T9 `IOCB_CMD_POLL 提交期 = -EINVAL`：POLL 已实现，memfd 上
   `POLL + mask=POLLIN` 提交成功（1 条）且事件 `res=1`。
2. T44 判据 6 `POLL 提交期 = -EINVAL`：同上订正为提交成功并消费该事件
   （`res=1`），其余坏 opcode（NOOP/4/99）断言不变。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_sp_rd_ready`/`lx_sp_wr_ready`
  全档化 + AIO POLL 提交期判序、就绪扫描、pending 表、getevents 扫描、
  cancel 取消、setup/reset 清理。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t49` 正向/反假绿覆盖 + main
  接线 + 2 处旧断言订正。
- `docs/Linux二进制100%兼容-T49-POSIX-AIO-IOCB-CMD-POLL-选型与判据.md`
  （本文，CRLF-pure）+ `docs/README.md` / `docs/README.en.md` 索引（LF-only）。
- 路线图 §3 / §3.2 新增 T49 行（并更新 §3 标题 / §4 里程碑 / §7 列表）、
  `docs/已知限制.md` 追一条边界。
