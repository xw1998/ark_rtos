# T50：POSIX AIO `io_getevents`/`io_pgetevents` 阻塞与超时等待（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T44–T49 把 POSIX AIO 的 PREAD/PWRITE/PREADV/PWRITEV/FSYNC/NOOP/POLL 逐步做成
受限真实现，但 `io_getevents` 一直是「**从不阻塞**——timeout 与 usig 只做形状
校验不做等待」（源码注释与 `docs/已知限制.md` 都如此登记）。本批按 WSL2
Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）实测，把
`io_getevents` / `io_pgetevents` / `io_pgetevents_time64` 做成按 `min_nr` 与
`timeout` 真实等待的版本：先扫 pending、取走可用事件，`got < min_nr` 时按
timeout 记截止时刻、睡一个 **100 ms 时间片**并返回 `LX_RET_RETRY` 交给端口
重放；重放沿用首次算出的截止时刻与已取条数，事件到达即早醒，到期返回已取
条数，有未屏蔽待投递信号时无事件回 `-EINTR`、已有事件先返回已取条数；没有
重放能力的端口如实回 `-EAGAIN`（不假装睡到超时）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

WSL 6.18 实测读数（探针 `t50_probe.c`～`t50_probe6.c`，LP64，用户 `xw`；
AIO 三号自己包 syscall；`io_getevents` 的 timeout 是 native
`struct timespec`，`io_pgetevents`/`io_pgetevents_time64` 是
`struct __kernel_timespec`）：

| 用例 | WSL 6.18 实测 | 本层现状 | 本批判定 |
|------|---------------|---------|---------|
| 坏 timeout 指针（`ctx=0`） | `-EFAULT` | 不读 timeout，回 `-EINVAL` | **做成真实现（先读 timeout）** |
| 坏 timeout 指针 + `min=3 nr=2` | `-EFAULT`（先于 min>nr） | 回 `-EINVAL` | **同** |
| `ctx=0` + 合法 timeout | `-EINVAL` | 同 | **保持** |
| `min_nr<0` / `nr<0` / `min_nr>nr` / `min1 nr0` / `min=-1,nr0` | `-EINVAL` | 同 | **保持（`nr<0` 见边界 4）** |
| `min0 nr0` + `t=100ms` | `0`（不等） | 同 | **保持** |
| `events=NULL` / 坏 events + `t=0` 无事件 | `0`（不报 `-EFAULT`） | 开头无条件 `uev==0 → -EFAULT` | **改为拷贝时才校验** |
| 有 2 事件 + 坏 events + `t=0` | `-EFAULT` | 有事件时 `-EFAULT` | **保持** |
| `timeout={0,0}`：`min1 nr4` 空 | `0`（dt=0，不等） | 立即 0 | **同（非阻塞）** |
| `timeout={0,0}`：pending poll | `0`（dt=0） | 0 | **同** |
| `timeout={0,0}`：1 事件 `min2 nr4` | `1`（dt=0） | 1 | **同** |
| `timeout={0,0}`：2 事件 `min1 nr4` | `2`（dt=0） | 2 | **同** |
| 空 ctx `min1 nr4 t=100ms` | `0`（dt=100） | 0（立刻） | **做成真实现：睡满 deadline** |
| pending poll `min1 t=500ms` writer@50ms | `1`（dt=51，早醒） | 不阻塞 | **做成真实现（每时间片重放扫描）** |
| `min1 t=0` 空 ctx | `0`（dt=0） | 0 | **同** |
| `min0 nr4 t=100ms` 空 / 2 事件 | `0` / `2`（dt=0） | 同 | **同（min_nr=0 不等）** |
| 2 事件 `min4 nr4 t=100ms` | `2`（dt=100，等到 deadline 再返回已有条数） | 2（立刻） | **做成真实现** |
| 1 事件 `min2 t=500ms` + SIGALRM@50ms | `1`（dt=50，信号打断返回已取事件；事件已消费） | 1 | **做成真实现** |
| `timeout=NULL`（指针 0）pending writer@50ms | `1`（dt=50，无限等待直到够 min） | 不阻塞 | **做成真实现** |
| `timeout=NULL` + SIGALRM@50ms 无事件 | `-1 errno=4(EINTR)`（dt=51） | 0 | **同（-EINTR）** |
| `timeout=NULL` 空 ctx 无信号 | 挂住（无限等） | 0 | **做成真实现（无限重放）** |
| `timeout={-1,0}` | 挂住（视为无限） | — | **视为无限（边界 3）** |
| `timeout={0,-1}` | 挂住（视为无限） | — | **同** |
| `timeout={0,1000000000}` | dt=1000（归一化为 1s） | — | **归一化（边界 3）** |
| `timeout={0,1500000000}` | dt=1500 | — | **同** |
| `timeout={0,500000}` | dt≈1ms（向上取整到毫秒） | — | **同** |
| `nr=-1`：`min1 nr-1` 空/1 事件 | `0` / `1`（怪癖，视同不限） | `-EINVAL` | **不复制怪癖，保留 `-EINVAL`（边界 4）** |
| pending poll 唤醒后 `res` | `0x41` 等（含 RDNORM） | T49 口径 `0x1` | **不改 T49 口径（边界 10）** |

设计要点：
- **timeout 解析** `lx_aio_timeout_read(ua, layout, *p_inf, *p_ms)`：
  - `ua == 0` → 无限等待（`*p_inf = 1`，不写 errno）；
  - `ua != 0` → `lx_tspec_read()` 按调用号布局读（`io_getevents(4)` 用
    `LX_TS_NATIVE`，`io_pgetevents(292)`/`io_pgetevents_time64(416)` 用
    `LX_TS_W64`），拷贝失败 `-EFAULT`；
  - 按 WSL 实测不做 EINVAL 校验：`sec < 0` → 无限；`sec > 2147483` →
    `*p_ms = 0x7FFFFFFF`（截断，约 24.8 天）；否则
    `ns = sec*1e9 + nsec`（64 位有符号），`ns < 0` → 无限，`ns >= 0` →
    `*p_ms = (ns + 999999) / 1000000`（向上取整到毫秒，截断到
    `0x7FFFFFFF`）；`*p_ms == 0` 表示非阻塞（`timeout={0,0}`）。
- **per-task 等待状态** `s_aio_wait[ARKRTOS_TASK_MAX_NUM]`（新结构
  `lx_aio_wait_t`：`used / inf / ci / cookie / deadline_ms / got`）。沿用
  `s_sleep` / `s_sel_armed` 的「登记 + 睡一个时间片 + `LX_RET_RETRY` 重放」
  范式：重放时参数寄存器原样保留，状态只要存首次算出的 deadline 与已取条数
  `got`（以及 `ci`/`cookie` 做归属校验）。`cookie` 不匹配视为陈旧登记，
  先清再按首次进入处理。
- **入口判序**（对齐实测）：
  1) 若当前任务号合法且槽位 `used` 且 `cookie` 匹配且对应上下文仍有效
     → **重放路径**（不重读 timeout、不重复参数校验，`ci/inf/deadline/got`
     取自槽位）；
  2) 否则 **首次路径**：先读 timeout 指针（坏指针 `-EFAULT`，先于 ctx 与
     参数判定）→ `lx_aio_find(cookie)` 失败 `-EINVAL` → `min_nr<0 || nr<0
     || min_nr>nr` → `-EINVAL` → `nr == 0` → `0`；
  3) 两条路径都做 `lx_aio_pend_scan()` 后再从环拷贝事件到
     `uev + got*32`（每次最多 `nr - got` 条）；拷贝失败返回
     `(got > 0) ? got : -EFAULT`（事件不消费，回退缩从失败处继续）。
- **判定顺序**：
  1) `got >= min_nr` → 清状态，返回 `got`（`min_nr==0` 永远不等）；
  2) 非阻塞（`!inf && ms == 0`）→ 清状态，返回 `got`；
  3) 已到期（重放且 `(int32)(now - deadline_ms) >= 0`）→ 清状态，返回
     `got`（部分事件睡满 deadline 后返回已有条数）；
  4) 有未屏蔽待投递信号 `lx_sig_pending_unblocked()` → 清状态，返回
     `(got > 0) ? got : -EINTR`；
  5) 任务号非法（内核上下文）→ 清状态，返回 `got`（不阻塞）；
  6) `arkrtos_port_svc_restart(p_ctx) != 0` → 清状态，返回
     `(got > 0) ? got : -EAGAIN`（端口不能重放：如实拒绝，不假装睡过）；
  7) 首次进入且 `!inf` 时记 `deadline_ms = now + ms`；在临界区写槽位
     （`used=1, inf, ci, cookie, deadline_ms, got`），睡
     `min(LX_WAIT_SLICE_MS, deadline_ms - now)`（无限等待睡整个时间片），
     返回 `LX_RET_RETRY`。
- **三处分派**：`io_getevents(4)` 传 `LX_TS_NATIVE`，`io_pgetevents(292)`
  与 `io_pgetevents_time64(416)` 传 `LX_TS_W64`；`usig` 第 6 参仍只按既有
  T9 口径不解析。
- **清理**：`lx_proc_zero` 不管任务状态；`arkrtos_linux_abi_reset` 清整张
  `s_aio_wait`；`lx_io_destroy` 清 `cookie` 匹配的所有等待槽（避免已销毁
  cookie 的重放复活）；`lx_io_setup` 新上下文 cookie 不同，陈旧登记在下次
  进入时按 cookie 不匹配清除。

### 1.2 诚实边界

1. **100 ms 时间片粒度，惰性扫描无等待队列**：阻塞不是事件驱动唤醒，而是
   每个 `LX_WAIT_SLICE_MS`（100 ms）重放一次再扫 pending；事件早到时最多
   等一个时间片才发现（WSL 实测 50 ms 写入 dt=51；本层同用例实际要等下一个
   时间片或调用方被唤醒）。deadline 判定为毫秒粒度；亚毫秒超时向上取整为
   1 ms；超过 `0x7FFFFFFF` ms 截断（约 24.8 天）；实际唤醒时刻可能晚于
   deadline 最多一个时间片。
2. **重放沿用首次登记**：timeout 指针只在首次进入读一次；重放不重读用户
   内存、不重算 deadline（否则永远到不了期）。重放时 `got` 沿用首次计数，
   已拷贝给用户的事件不会重复写。
3. **负值/越界 timespec 口径按 WSL 6.18 实测**：不做 `-EINVAL`——
   `sec < 0` 或 `ns < 0` 视为无限等待；`nsec >= 1e9` 归一化为总纳秒数；
   这与 `lx_sel_rel_ms()`（epoll_wait/pselect6 用）的 `-EINVAL` 口径不同；
   本批不改 epoll/pselect6。
4. **`nr < 0` 不复制 Linux 怪癖**：WSL 6.18 把 `min1 nr-1` 视同不限（回
   0/1）；本层保留既有 `-EINVAL`，如实登记差异。
5. **`events` 指针只在确有事件要拷贝时校验**：无事件（或 `min_nr=0` 且无
   事件）时 `events=NULL`/坏指针不报 `-EFAULT`，返回 0；有事件而指针坏时
   `-EFAULT` 且事件仍在环中不消费。`timeout` 指针则**总是首次校验**
   （`timeout` 非 NULL 就 `copy_from_user`），坏指针 `-EFAULT` 先于 ctx
   查找与参数判定。
6. **`usig`（`io_pgetevents` 第 6 参）仍只做形状校验不解析**：沿用 T9
   边界，本批不改。
7. **无重放端口如实拒绝**：`arkrtos_port_svc_restart` 不可用时，若已取到
   事件（`got > 0`）返回已取条数，否则 `-EAGAIN`，绝不假装睡到超时或返回
   0；任务号非法（内核上下文）不阻塞直接返回 `got`。
8. **等待状态按任务号索引**：容量 `ARKRTOS_TASK_MAX_NUM`，同一任务同一时刻
   只支持一个在等的 `io_getevents`（与 `s_sleep`/`s_sel_armed` 同范式）；
   `io_destroy` 与全量 reset 清对应登记。
9. **不改 T49 的 `res` 口径**：pending poll 唤醒后仍返回掩码子集（如
   `res=0x1` 而非 Linux 的 `0x41`），T49 断言不动。
10. **改动范围**：不改号表、不触碰 17 个用户 WIP 文件、不改 ppoll/epoll
    既有实现；本批按用户指示不跑全量 `ci_gate`/覆盖率（留长期目标收尾
    统一跑），只跑八档宿主 + 三门禁。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - AIO 段（`lx_aio_ctx_t` 之后）：新增 `lx_aio_wait_t` 与
    `s_aio_wait[ARKRTOS_TASK_MAX_NUM]`、`lx_aio_timeout_read()`、
    `lx_aio_wait_forget()`；
  - `lx_io_getevents`（约 31798）：重写为带重放语义，签名加 `uint8 layout`；
    time put timeout 读首次、`uev` 懒校验、`got < min_nr` 时登记 deadline
    + 时间片重放；
  - 分派 `LX_SYS_IO_GETEVENTS` / `LX_SYS_IO_PGETEVENTS` /
    `LX_SYS_IO_PGETEVENTS_TIME64`（约 37170）：传布局；
  - `lx_io_destroy`（约 31580）：清该 cookie 的等待槽；
  - `arkrtos_linux_abi_reset`（约 38920）：清整张 `s_aio_wait`。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t50`（参数判序与参数校验 /
  懒 events 校验 / 非阻塞 / 阻塞超时 / 早醒 / 部分事件睡满 / 信号打断 /
  无限等待 / 负值与归一化 / 无重放端口 / 清理与三号同路径），在
  `t_t49(&c);` 后接线；订正 1 处旧断言（见 §2.3）。

## 2. 判据

### 2.1 正向判据（全部要有宿主断言）

1. 判序与参数校验：坏 timeout 指针（`g_from_budget=0` 或坏地址）+ `ctx=0`
   → `-EFAULT`；坏 timeout 指针 + `min3 nr2` → `-EFAULT`；`ctx=0` + 合法
   timeout → `-EINVAL`；`min_nr<0` / `nr<0` / `min_nr>nr` / `min1 nr0` →
   `-EINVAL`；`nr==0`（`min0 nr0`，任意 timeout）→ `0`。
2. `events` 懒校验（旧 T9 订正）：空 ctx、`min0 nr1`、`events=NULL`、
   `timeout=NULL` → `0`；`min0 nr1`、`events=NULL`、有 1 事件 → `-EFAULT`
   且事件不消费（改用合法 `events` 重取得 1 条）；有 2 事件 + 坏 events 指针
   + `t=0` → `-EFAULT`。
3. `timeout={0,0}` 非阻塞：空 ctx `min1 nr4` → `0` 且 `g_block_calls` 不增；
   1 事件 `min2 nr4` → `1`；2 事件 `min1 nr4` → `2`；pending poll `min1 nr4`
   → `0` 不睡。
4. 空 ctx 阻塞超时：`min1 nr4 timeout=100ms` → `LX_RET_RETRY`（`ck_pending`）
   且睡了 1 次、`g_block_ms=100`；`g_ms` 未到 deadline 重放仍 `LX_RET_RETRY`；
   `g_ms` 推到 deadline 重放 → `0`、状态清（下一次调用不沿用旧 deadline）。
5. 早醒（pending poll + 超时）：pipe 读端 `POLLIN` 提交（pending）后
   `getevents(min1, nr4, timeout=500ms)` → `LX_RET_RETRY`；写 pipe 1 字节；
   `g_ms` 只推进 50ms 重放 → 返回 `1`、`res=0x1`（不等到 500ms）。
6. 部分事件睡满 deadline：环里先放 2 条事件，`min4 nr4 timeout=100ms` →
   首次拷贝 2 条后 `LX_RET_RETRY`（`got=2` 已持久化、2 条已消费）；`g_ms`
   未到期重放仍 `LX_RET_RETRY` 且不重复拷贝；到 deadline 重放返回 `2`；
   之后 `min1 t=0` 回 `0`。
7. 信号打断：装投递不到的处理函数并 `kill` 自己留下待投递信号（`SIGUSR1`
   未屏蔽）——无事件 `min1 nr4 t=100ms` → `-EINTR` 且清状态；已有 1 条事件
   （`<min2`）`min2 nr4 t=500ms` → 返回 `1`（事件已消费）且清状态；之后
   屏蔽该信号并 `min1 t=0` → `0`。
8. 无限等待（`timeout=NULL`）：空 ctx `min1 nr4` → `LX_RET_RETRY`；把
   `g_ms` 推很大重放仍 `LX_RET_RETRY`（不超时）；写 pipe 后重放 → `1`；
   另测无事件 + 信号 → `-EINTR`。
9. 负值与归一化：`timeout={-1,0}` 与 `{0,-1}`（native 布局）→ `LX_RET_RETRY`
   且 `g_ms` 推大后仍 `LX_RET_RETRY`（视为无限）；`{0,1000000000}` 首次
   阻塞后 `g_ms` 推到 +999ms 重放仍 retry、+1000ms 重放到期回 `0`；
   `{0,1500000000}` 同理 +1500ms；`{0,500000}` → `deadline=now+1`
   （+1ms 到期）。
10. 重放沿用首次 deadline：首次 `t=100ms` 时 `g_ms=1000`；把用户 timeout
    内存改写成 `{0,999*1e6}` 后重放，`g_ms=1100` 时到期回 `0`（不重读）。
11. 无重放端口：`g_restart_rc=-1`（或默认档端口缺省）时，空 ctx
    `min1 timeout=NULL` → `-EAGAIN`（不假装）；已有 2 条 `min4 nr4 t=100ms`
    → 返回 `2`（已取条数）；`g_block_calls` 不增。`g_restart_rc=0` 时恢复
    重放行为。
12. 三号同路径与布局：`io_getevents(4)` 用 native timespec 布局（ILP32
    8 字节），`io_pgetevents(292)` 与 `io_pgetevents_time64(416)` 用 16 字节
    `__kernel_timespec` 布局；三者对同一 pending+timeout 场景都走阻塞重放
    并返回 `1`；`io_pgetevents` 带第 6 参 `usig` 不解析（0 或非 0 均不报
    错）。
13. 清理：`io_destroy` 后该 cookie 的等待槽清空（重放中的 cookie 再调用
    按首次路径回 `-EINVAL`，不复活旧 deadline）；`fresh(c)`（reset）后无
    残留（新上下文 `min1 timeout=NULL` 从零开始阻塞而不是沿用旧 got）。
14. 不回退：T9/T44/T45/T47/T48/T49 既有断言全部通过；八档宿主
    （default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
    组合与 SIGIO 档只允许 62 条 `ARKRTOS_IMAGE_SIGN_KEY redefined` 噪音；
    `linux_abi_gate` 14 passed、`warn_gate` 322 TU 零告警、
    `icount_stack_gate` 10 passed。

### 2.2 反假绿判据（防「只改注释不真睡」/「把超时写成忙等」）

1. 只删掉「从不阻塞」注释但没加重放状态：判据 4/8 的 `ck_pending` 必红。
2. 重放时每次重算 deadline（从当前 `now` 再加 timeout）：判据 4/9/10 永远
   到不了期必红。
3. 重放时丢失 `got`：判据 6 返回条数错、或首次拷贝的 2 条被重复覆盖必红。
4. 重放时重新从环取已交给用户的事件：判据 6 条数 > 2 或内容错必红。
5. 不先读 timeout 指针：判据 1 的 `-EFAULT` 顺序对调（ctx 先判会回
   `-EINVAL`）必红。
6. 复用 `lx_sel_rel_ms()` 对 timespec 做 `-EINVAL` 校验：判据 9 的负值与
   `nsec>=1e9` 归一化必红。
7. `timeout=NULL` 当 0（非阻塞）：判据 8 空 ctx 直接回 0 必红；反过来
   `{0,0}` 当无限等待：判据 3 挂成 retry 必红。
8. `min_nr==0` 也睡：判据 2/3 的 `g_block_calls` 不增必红。
9. 不等 `min_nr`（有 1 条就立即返回）：判据 6 首次就返回 2 而非 `ck_pending`
   必红；反过来等到 `nr` 条：判据 6 到期返回 2 必红。
10. 信号路径不先返回已取事件：判据 7 有 1 条时回 `-EINTR` 而非 1 必红；
    无事件回 0 而非 `-EINTR` 必红。
11. 无重放端口时假装等到超时（返回 0）：判据 11 的 `-EAGAIN` 必红；
    `g_block_calls` 不增也必红。
12. 状态清理漏掉（`forget` 未清）：判据 13 之后的下一条用例会继承旧
    deadline/got（判据 8 或 14 必红）；三门禁（`linux_abi_gate`、
    `warn_gate`、`icount_stack_gate`）全绿；本批不跑全量 `ci_gate`/覆盖率
    （按用户指示留长期目标收尾统一跑）。

### 2.3 旧断言按 Linux 对齐订正（必须记录）

1. T9 `getevents events 为空 = -EFAULT`（`min0 nr1, events=NULL,
   timeout=NULL`）：WSL 6.18 在无事件且 `min_nr=0` 时回 `0`（不校验
   `events` 指针，只在确有事件要拷贝时才 `-EFAULT`），订正为 `0`；T9 的
   「有事件但用户缓冲坏 = -EFAULT 且事件仍在」断言保留不变。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_aio_wait_t`/`s_aio_wait`、
  `lx_aio_timeout_read`、`lx_aio_wait_forget`、`lx_io_getevents` 阻塞重放、
  三处分派传布局、`io_destroy`/reset 清理。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t50` 正向/反假绿覆盖 + main
  接线 + 1 处旧断言订正。
- `docs/Linux二进制100%兼容-T50-POSIX-AIO-io_getevents阻塞与超时等待-选型与判据.md`
  （本文，CRLF-pure）+ `docs/README.md` / `docs/README.en.md` 索引（LF-only）。
- 路线图 §3 / §3.2 新增 T50 行（并更新 §3 标题 / §4 里程碑 / §7 列表）、
  `docs/已知限制.md` 追一条边界。
