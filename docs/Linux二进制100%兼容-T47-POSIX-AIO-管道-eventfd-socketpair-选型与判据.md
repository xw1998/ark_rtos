# T47：POSIX AIO 对管道 / eventfd / socketpair 的受限真实现（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T9/T44/T45 把 POSIX AIO 的提交期校验、RESFD 通知、文件类对象读写做得与
Linux 一致，但非寻址对象（管道、eventfd、socketpair）的 `PREAD`/`PWRITE`
仍走「`nb==0 -> 0`、`buf==0 -> -EFAULT`」的通用早判并落到 `-ESPIPE`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）实测，
把 AIO 对这三类对象的 `PREAD`/`PWRITE`/`PREADV`/`PWRITEV` 做成受限真实现：
复用本内核既有管道/eventfd/socketpair 对象原语，并按 Linux 顺序对齐
「空/EOF/EAGAIN 先于 `-EFAULT`」「读端关闭 `-EPIPE`+SIGPIPE 先于 `buf`
判」「eventfd 无 write_iter → 提交期 `-EINVAL`」「向量读按 iovec 散布」。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

WSL 6.18 实测读数（探针 `t47_probe*.c`，LP64）：

| 对象 / 操作 | WSL 6.18 实测 | 本层现状 | 本批判定 |
|------------|---------------|---------|---------|
| 管道（`pipe2 O_NONBLOCK`）PREAD 空 | 完成 `res=-EAGAIN(-11)` | 通用早判 `nb==0 -> 0`，再 `-ESPIPE` | **做成真实现** |
| 管道 PREAD 有数据（4B，`nb=16`） | `res=4` | 同上 | 同 |
| 管道 PREAD EOF | `res=0` | 同上 | 同 |
| 管道 PREAD `n=0` | `res=0` | 通用早判 `nb==0 -> 0`（巧合一致） | 由 helper 统一返回 0 |
| 管道 PREAD `off=-1` | 提交期 `-EINVAL` | T45 已做（off<0 提交期） | **保持** |
| 管道写端 PREAD / 读端 PWRITE | 提交期 `-EBADF` | T45 访问模式已做（`O_ACCMODE`） | **保持** |
| 管道 PREAD `buf=0` 空 | `-EAGAIN`（不是 EFAULT） | `buf==0` 先判 → `-EFAULT` | **订正顺序** |
| 管道 PREAD `buf=0` 有数据 | `-EFAULT` | 同上 | 同 |
| 管道 PREAD `buf=0` EOF | `0` | 同上 | 同 |
| 管道 PWRITE 4B | `res=4` | `-ESPIPE` | **做成真实现** |
| 管道 PWRITE 满管道 | `-EAGAIN` | `-ESPIPE` | 同 |
| 管道 PWRITE 读端关闭 | 完成 `-EPIPE(-32)` + 投 SIGPIPE | `-ESPIPE` | 同（复用 `lx_pipe_write_pi`） |
| 管道 PWRITE `buf=0` 读端开着 | `-EFAULT` | — | 同 |
| 管道 PWRITE `buf=0` 读端已关 | `-EPIPE` + SIGPIPE（peer-closed 先于 buf 判） | — | **订正顺序** |
| 管道 PWRITE `n=0` | `0` | — | 同 |
| 管道 PWRITE 有 100 空闲写 5000 | `-EAGAIN`（超 `LX_PIPE_BUF`） | — | 同（本内核 `LX_PIPE_BUF=256`，如实登记） |
| PREADV/PWRITEV | 与单段一致 | `-ESPIPE` | **做成真实现** |
| `off=LLONG_MAX-1, n=4` | 提交期 `-EINVAL` | T45 已做 | **保持** |
| `off=LLONG_MAX-4, n=4` | 完成 `res=4` | T45 已做（`off+total == LLONG_MAX` 允许） | **保持** |
| 阻塞 fd（无 `O_NONBLOCK`）空管道 PREAD | 阻塞在 `io_submit` | — | **不做阻塞**：按非阻塞尝试返回 `-EAGAIN`（如实登记边界） |
| eventfd PREAD `n=8` 空 | `-EAGAIN` | `-ESPIPE` | **做成真实现** |
| eventfd PREAD `n=8` count=5 | `res=8`，读回 5 | `-ESPIPE` | 同 |
| eventfd PREAD `n=4` 或 `n=0` | `-EINVAL` | `-ESPIPE` | 同 |
| eventfd PREAD `n=16` | `res=8`（只取 8 字节） | — | 同 |
| eventfd PREAD `off=0/2/8` | 忽略 offset，正常读 | — | 同 |
| eventfd PREAD `off=-1` | 提交期 `-EINVAL` | T45 已做 | **保持** |
| eventfd PREAD `buf=0` count>0 | `-EFAULT`，count 未被消费 | — | 同（失败回滚） |
| eventfd PREAD `buf=0` 空 | `-EAGAIN` | — | 同 |
| eventfd PREADV 总长 8（1×8 或 2×4） | `res=8`，按 iovec 顺序散布 | — | **做成真实现** |
| eventfd PREADV 总长 16（2×8） | `res=8`（只写前 8） | — | 同 |
| eventfd PREADV 总长 4 / 0 | `-EINVAL` | — | 同 |
| eventfd PREADV `8+bad`（第二段 NULL） | `res=8`（不碰第二段） | — | 同 |
| eventfd PREADV `bad only` | `-EFAULT` | — | 同 |
| eventfd PWRITE / PWRITEV | 提交期 `-EINVAL`（无 write_iter） | `-ESPIPE` | **提交期 `-EINVAL`** |
| eventfd 坏 `fildes=999` | 提交期 `-EBADF`（fildes 先于对象判） | — | 同 |
| socketpair `SOCK_STREAM` PREAD 空/部分/EOF | `-EAGAIN` / 4 / 0 | `-ESPIPE` | **做成真实现** |
| STREAM PREAD `buf=0` 空/有数据/EOF | `-EAGAIN` / `-EFAULT` / `0` | — | 同（顺序订正） |
| STREAM PREADV 2+8 有 5B | `res=5` | — | 同 |
| STREAM PWRITE 4B / peer closed | `4` / `-EPIPE`+SIGPIPE | — | 同 |
| STREAM `n=0` PREAD/PWRITE | `0` | — | 同 |
| socketpair `SOCK_DGRAM` PREAD 空 | `-EAGAIN` | `-ESPIPE` | 同 |
| DGRAM PWRITE 5B / PREAD want=3 有 5B | `5` / `3`（截断整条消费） | — | 同 |
| DGRAM peer closed PREAD | `-EAGAIN` | 本内核既有语义 `-ECONNREFUSED` | **沿用本内核，如实登记差异** |
| DGRAM peer closed PWRITE | `-ECONNREFUSED`（无 SIGPIPE） | — | 同 |
| `SOCK_SEQPACKET` PREAD 空 / 部分 / peer closed | `-EAGAIN` / 3 / 0 | — | 同 |
| SEQPACKET peer closed PWRITE | `-EPIPE` + SIGPIPE | — | 同 |
| DGRAM/SEQPACKET PREADV（有 5B） | 整条读、按 iovec 散布返回 5 | — | **做成真实现**（用 kbuf 整条读再散布，不逐段截断） |
| timerfd/signalfd/inotify 等非寻址 fd | — | AIO `-ESPIPE` | **本批不做**，如实登记 |

设计要点：
- AIO 复用本内核既有对象原语（`lx_pipe_read_pi` / `lx_pipe_write_pi` /
  `lx_sp_read` / `lx_sp_write` / `lx_evfd_read`），给它们加 `nb_only` 参数，
  AIO 传 1，`read(2)`/`write(2)` 传 0；非阻塞条件改为 `(nb_only != 0) || O_NONBLOCK`。
- `ua==0`（用户缓冲区空）判后移到真正拷贝数据的分支：空 / EOF / EAGAIN /
  EINTR / sleep 分支不碰 `ua`；有数据才 `-EFAULT`；管道写端把「读端已关闭」
  判提到 `ua==0` 之前（`-EPIPE` + SIGPIPE 先于 buf 判）。
- eventfd 向量读：总长 <8 完成 `-EINVAL`，≥8 取 8 字节按 iovec 顺序散布
  （拷贝失败回滚 count），返回 8。
- AIO `lx_aio_run`/`lx_aio_run_vec`/`lx_aio_rw` 加 `p_ctx` 参数透传；按对象
  kind 分派：`LX_FD_PIPE_R`/`LX_FD_PIPE_W`/`LX_FD_SOCKPAIR`/`LX_FD_EVENTFD`
  走对应 helper；`FILE`/`MEMFD`/`DIR` 保持原逻辑。
- DGRAM/SEQPACKET 向量读不得逐段 `lx_aio_rw`（会截断报文/丢消息）：改用
  `lx_sp_read(p_ctx, idx, 0ul, total, 0u, tmp_kbuf, 1)` 读进 `uint8 tmp[LX_PIPE_BUF]`，
  再把读到的 `r` 字节按 iovec 顺序 `copy_to_user` 散布。

### 1.2 诚实边界

1. **仍是提交即同步完成模型**：阻塞 fd（无 `O_NONBLOCK`）在 AIO 里按非阻塞
   尝试处理——空/满返回 `-EAGAIN`，而不像 Linux 那样在 `io_submit` 里阻塞；
   有数据/有空间时结果与 Linux 相同。本层没有异步引擎，不假装异步。
2. **复用本内核对象原语，因此继承其既有差异**：DGRAM peer-closed PREAD 本
   内核为 `-ECONNREFUSED`（Linux 6.18 实测 `-EAGAIN`，属 T23 既有差异）；
   管道环缓冲为 `LX_PIPE_BUF=256` 字节而非 Linux 64KB；socketpair 单条报文
   上限 256 字节。
3. **只做管道 / eventfd / socketpair 三类对象**；timerfd、signalfd、inotify
   等其他非寻址 fd 的 AIO `PREAD`/`PWRITE` 仍完成期 `-ESPIPE`，本批不覆盖。
4. **eventfd 无 write_iter**：AIO `PWRITE`/`PWRITEV` 对 eventfd 提交期
   `-EINVAL`；`PREADV` 总长 <8 完成 `-EINVAL`、≥8 取 8 字节散布；`PREAD`
   `n=16` 仍只取 8 字节。
5. **`buf=0` 判序对齐 Linux**：空/EOF/EAGAIN 先于 `-EFAULT`（管道/流式
   socketpair/eventfd），有数据才 `-EFAULT`；管道写端/流式 socketpair
   peer-closed 的 `-EPIPE`+SIGPIPE 先于 buf 判。该顺序订正同样作用于现有
   `read(2)`/`write(2)` 路径（共享 helper）；若既有宿主断言依赖旧顺序，
   按 Linux 对齐订正并如实记录。
6. **只处理 iovec 向量读的散布**：AIO `PWRITEV` 对管道/流式 socketpair 仍
   按 iovec 逐段写（与 Linux 连续写语义一致）；DGRAM/SEQPACKET 的 `PWRITEV`
   仍受单条报文 `LX_PIPE_BUF` 上限约束，超长 `-EMSGSIZE`。
7. **SIGPIPE 仍是本层既有语义**：投递为置 pending 信号位，不是真信号死亡。
8. **WSL 实测只作语义核对**：所有读数来自 WSL2 Ubuntu 24.04 内核 6.18 的
   用户态探针，未抓内核源码，如实注明。
9. **提交失败不压事件、不通知 eventfd**（沿用 T44/T45 判序）；本批不新增
   提交期字段。
10. **不改号表、不触碰 17 个用户 WIP 文件**。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - 声明与定义：`lx_evfd_read`（约 3020）、`lx_pipe_read_pi`（约 4406）、
    `lx_pipe_read`/`lx_pipe_write` 包装（约 4497/4626）、`lx_pipe_write_pi`
    （约 4510）、`lx_sp_read`（约 5469）、`lx_sp_write`（约 5601）——加
    `nb_only` 参数，`ua==0` 判后移，管道写端 readers 判提前；
  - 新增 eventfd 向量读辅助（总长 <8 `-EINVAL`，取 8 字节散布，失败回滚）；
  - `lx_aio_precheck`：eventfd `PWRITE`/`PWRITEV` 提交期 `-EINVAL`；
  - `lx_aio_rw` / `lx_aio_run_vec` / `lx_aio_run`（约 30409/30480/30524）
    加 `p_ctx` 参数并按 kind 分派；`lx_io_submit`（约 30726）改传 `p_ctx`；
  - 全部既有 helper 调用点补 `nb_only=0`（约 5796、5814、11924、11934、
    11963、12131、12144、12178、12854、12907）。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `static void t_t47(t_ctx *c)`
  （在 `t_t46` 之后、`#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */` 之前），
  `main` 中 `t_t46(&c);` 后接线。

## 2. 判据

### 2.1 正向判据（全部要有宿主断言）

1. 非阻塞管道 PREAD 空 → 事件 `res=-EAGAIN`；写入 4 字节后 PREAD `nb=16`
   → `res=4` 且数据正确；读空后 PREAD → `res=0`（EOF）。
2. 管道 PREAD `buf=0`：空 → `-EAGAIN`；有数据 → `-EFAULT`；EOF → `0`。
3. 管道 PWRITE 4 字节 → `res=4` 对端可读；写满 → `-EAGAIN`；对端关闭 →
   `-EPIPE` 且置 pending SIGPIPE；`buf=0` 对端开着 → `-EFAULT`；`buf=0`
   对端已关 → `-EPIPE`；`n=0` → 0。
4. 管道 PREADV/PWRITEV 与单段一致（空 `-EAGAIN`、EOF 0、写 4 读 4）。
5. 管道写端 PREAD / 读端 PWRITE 提交期 `-EBADF`；`off=-1` 提交期 `-EINVAL`；
   `off=LLONG_MAX-1, n=4` 提交期 `-EINVAL`；`off=LLONG_MAX-4, n=4` 完成 `4`。
6. eventfd PREAD：空 → `-EAGAIN`；count=5 `n=8` → `res=8` 读回 5；`n=4`
   与 `n=0` → `-EINVAL`；`n=16` → `res=8`；`off=8` 正常读；`off=-1` 提交期
   `-EINVAL`；`buf=0` count>0 → `-EFAULT` 且 count 未消费，空 → `-EAGAIN`。
7. eventfd PREADV：2×4 → `res=8` 按 iovec 散布；1×8 → 8；2×8 → 8（只写
   前 8）；总长 4 / 0 → `-EINVAL`；`8+bad` → 读回 8 且不碰第二段；`bad only`
   → `-EFAULT`。
8. eventfd PWRITE / PWRITEV 提交期 `-EINVAL`；坏 fildes=999 提交期 `-EBADF`。
9. socketpair `SOCK_STREAM`：PREAD 空 `-EAGAIN`、4B 部分读、EOF 0；`buf=0`
   三态顺序（空 `-EAGAIN`/有数据 `-EFAULT`/EOF 0）；PREADV 2+8 有 5B → 5；
   PWRITE 4 → 4；peer closed PWRITE → `-EPIPE` + pending SIGPIPE；`n=0` → 0。
10. socketpair `SOCK_DGRAM`：PREAD 空 `-EAGAIN`；PWRITE 5 读 5；want=3 有 5
    → 3（截断整条）；peer closed PWRITE → `-ECONNREFUSED`；peer closed PREAD
    → 本内核 `-ECONNREFUSED`（登记与 Linux `-EAGAIN` 差异）；PREADV 2+8 有 5B
    → 5 且按 iovec 散布。
11. socketpair `SOCK_SEQPACKET`：PREAD 空 `-EAGAIN`；PWRITE 5 读 3 → 3；
    peer closed PREAD → 0；peer closed PWRITE → `-EPIPE` + SIGPIPE。
12. 提交期失败（管道写端 PREAD、eventfd PWRITE、off=-1、坏 fildes）不压
    事件、不通知 RESFD eventfd（SELECT 档验证 eventfd 计数不变）。

### 2.2 反假绿判据（防「只把 -ESPIPE 换成 -EAGAIN」）

1. 如果仍走通用早判（`nb==0 -> 0`、`buf==0 -> -EFAULT`）：判据 1 的 `n=0`/
   `-EAGAIN` 与判据 2 的 `buf=0` 顺序必红。
2. 如果只给 `-ESPIPE` 分支换返回码而不真调用对象原语：判据 1（读到 4 字节
   且数据正确）、判据 3（写到对端可读）、判据 6（count 真被清 0）必红。
3. 如果 `buf=0` 仍先判 EFAULT：判据 2/6/9 的「空 → -EAGAIN、EOF → 0」必红。
4. 如果管道写端 `readers==0` 判在 `ua==0` 之后：判据 3 的「`buf=0` 对端已关
   → -EPIPE」必红。
5. 如果 eventfd 向量读逐段读（第一次读走 8 字节后剩下 0）：判据 7 的
   「2×4 → 8 且两段都有值」必红；若按 iovec 逐段 `lx_evfd_read` 实现，第二段
   会得 `-EAGAIN`，判据 7 暴露。
6. 如果 DGRAM 向量读逐段 `lx_aio_rw`：判据 10 的「2+8 有 5B → 5 且按 iovec
   散布」与报文边界（后续再读应为空）必红。
7. 如果 eventfd PWRITE 仍落到完成期 `-ESPIPE`：判据 8（提交期 `io_submit`
   返回 `-EINVAL`）必红。
8. 如果访问模式/off 提交期检查被 helper 改写破坏：判据 5、8 必红。
9. 新用例必须走真实入口：`io_setup`/`io_submit`/`io_getevents` 及
   `pipe2`/`eventfd2`/`socketpair`，不得只调内部 helper。
10. eventfd/socketpair 用例用 `#if (ARKRTOS_USE_LINUX_SELECT == 1)` 等与既有
    档位条件一致的保护；八档（default/socket/64/fork/组合/sigio/
    sigio_socket/sigio_64）0 failed；只允许组合/SIGIO 档 62 条
    `ARKRTOS_IMAGE_SIGN_KEY redefined` 噪音。
11. 既有 T9/T44/T45/T23 断言因 `ua` 判序订正而变动时，必须按 Linux 对齐
    订正并在提交说明/已知限制如实记录，不得为了让旧断言过而保留错误顺序。
12. 三门禁（`linux_abi_gate` 14 passed、`warn_gate` 322 TU 零告警、
    `icount_stack_gate` 10 passed）全绿；本批不跑全量 `ci_gate`/覆盖率
    （按用户指示留长期目标收尾统一跑）。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`：helper `nb_only` 参数 + `ua==0` 判序
  订正 + eventfd 向量读 + `lx_aio_precheck` eventfd PWRITE `-EINVAL` +
  `lx_aio_*` 分派与 `p_ctx` 透传 + 注释。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t47` 正向/反假绿覆盖 + main 接线。
- `docs/Linux二进制100%兼容-T47-POSIX-AIO-管道-eventfd-socketpair-选型与判据.md`
  （本文）+ `docs/README.md` / `docs/README.en.md` 索引。
- 路线图 §3.2 新增 T47 行（并更新 §3 标题/§4 里程碑/§7 列表）、
  `docs/已知限制.md` 追一条边界。
