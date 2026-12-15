# T37：epoll 边沿触发 / ONESHOT / HUP·ERR·RDHUP 语义（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T3 的 `epoll` 只按水平触发报 `EPOLLIN`/`EPOLLOUT`，`EPOLLET` 位被接受但不生效，
`EPOLLONESHOT` 与 `EPOLLRDHUP`/`EPOLLHUP`/`EPOLLERR` 一律不报。本批在
`arkrtos_linux_abi.c` 的 SELECT 档内把这三块补成**受限真实现**：
`EPOLLONESHOT` 报一次后 disarm、`EPOLL_CTL_MOD` 重新 arm；`EPOLLET` 按 wait/
就绪探针观察到的就绪位跳变只报新边沿；`EPOLLHUP`/`EPOLLERR` 不受关注位约束恒报、
`EPOLLRDHUP` 按关注位报（管道与 socketpair 的端点状态可判）。不改号表、不动
VFS、不动用户 WIP 文件。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| `EPOLLONESHOT`(1<<30) | 位被接受但无效果，每次 wait 都重复报 | **改（受限真实现）** | Linux 报一次后该 watch 被 disable，必须 `EPOLL_CTL_MOD` 重新 arm；线程池多线程 `epoll_wait` 常用 |
| `EPOLLET`(1<<31) | 位被接受但按水平触发重复报 | **改（受限真实现，观察式边沿）** | `ep_item` 记最近一次报告时的就绪位 `et_last`；wait/探针只在 `out & ~et_last != 0` 时报，且把 `et_last = out`；`out==0` 时把 `et_last` 清 0，下一次重新就绪可再报 |
| `EPOLLHUP`(0x10)/`EPOLLERR`(0x8) | 永不置位 | **改（按端点状态真判）** | 管道读端 `writers==0` → HUP；管道写端 `readers==0` → ERR；socketpair 对端消失（读向管道 `writers==0`）→ HUP；三者**不受关注位约束恒报**（与 Linux 一致） |
| `EPOLLRDHUP`(0x2000) | 永不置位 | **改（受限真实现）** | 仅 `SOCK_STREAM` socketpair 端点在对端 `shutdown(SHUT_WR)` 或对端消失时报，且**只在该 watch 的关注位里有 `EPOLLRDHUP` 时才报**；管道/非 STREAM 不报 |
| 旧有 `EPOLLIN`/`EPOLLOUT` 水平触发、`epoll_ctl` 判序、池上限、12B packed 布局 | T3 已实现 | **不动** | 旧断言原样通过 |
| `EPOLLPRI`/`EPOLLEXCLUSIVE`/`EPOLLWAKEUP`/嵌套 epoll 唤醒回调 | 无 | **不做** | 本层无带外数据/唤醒回调模型；嵌套 epoll 仍走轮询就绪判定 |
| `inotify`/`fanotify`/其它号 | T36 等已冻结 | **不动** | 不同批 |

### 1.2 诚实边界

1. **`EPOLLET` 是「抓取时观察到的边沿」**：本层没有内核唤醒回调，就绪只在
   `epoll_wait`/`epoll_pwait`/`epoll_pwait2` 或就绪探针（select/poll/嵌套 epoll）时刻采样。
   若用户两次 wait 之间把数据读空又立刻来了新数据、且中间没有任何一次 wait/探针看到
   空就绪，`et_last` 仍为旧值，第二次边沿会**漏报**（水平触发不受影响）。这是单地址
   空间轮询模型的真实边界，不声称与 Linux 回调式 ET 逐拍等价。
2. **`EPOLLET` 报告的是「当前完整就绪集」而不是只回新位**：命中边沿后写出的
   `events` 是本次算出的完整 `out`（含已就绪的旧位），与 Linux 返回当前事件集一致；
   `et_last` 更新为这个 `out`。
3. **`EPOLLET` 下的 `out==0` 才会清 `et_last`**：只要该 watch 仍就绪，重复 wait
   不再报；用户把就绪状态消费掉并让某次 wait/探针观察到 `out==0` 后，下一次就绪重新报。
4. **`EPOLLONESHOT` 只在事件成功写进用户数组后 disarm**：该次 wait 因 `maxev` 截断
   未轮到的 watch、或 `copy_to_user` 失败的 watch 不 disarm。
5. **`EPOLL_CTL_MOD` 无条件重新 arm 并清 `et_last`**（即使 mask 不变）；`ADD` 初始
   `disarmed=0`、`et_last=0`；`DEL` 清项即清状态。
6. **`EPOLLHUP`/`EPOLLERR` 不受关注位约束**（与 Linux 一致），即使 watch 只关注
   `EPOLLIN` 也报；`EPOLLRDHUP` 受关注位约束。
7. **`EPOLLRDHUP` 只对 `SOCK_STREAM` socketpair 报**：对端 `shutdown(SHUT_WR)` 或
   对端消失（对向读管道 `writers==0`）时置位；`SOCK_DGRAM`/`SOCK_SEQPACKET` 与管道
   不报 RDHUP（管道 EOF 走 HUP 口径）。
8. **socketpair 对端消失同时报 `EPOLLHUP`（全部三种 socketpair 类型）**；对端仅
   `shutdown(SHUT_WR)` 只报 `EPOLLRDHUP`（STREAM），不报 HUP。
9. **管道端点判据沿用既有 `lx_poll_revents` 口径**：`LX_FD_PIPE_R` 且 `writers==0`
   → `EPOLLHUP`；`LX_FD_PIPE_W` 且 `readers==0` → `EPOLLERR`；标准流 fd 0/1/2 的
   别名按落地对象判（若别名是管道则同样适用）。
10. **不做内核级 readiness 回调/阻塞队列**：仍沿用 T3 的时间片重放，`lx_ep_any_ready`
    与 `epoll_wait` 必须用同一份判定（含 disarm 与 ET 条件），否则 select/poll 会与
    epoll_wait 给出不一致的就绪。
11. **无 `EPOLLPRI`/`EPOLLEXCLUSIVE`/`EPOLLWAKEUP`**：位仍被接受但不产生行为，
    不假装支持。
12. **不改变事件位校验**：既有 `epoll_ctl` 对未知位/零位不额外拒绝（T3 口径），本批
    只新增 `0x2000`/`0x40000000`/`0x80000000` 三个被识别的位语义。

### 1.3 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`（CRLF-pure）：
  - 常量 `LX_EPOLLRDHUP`(0x2000) 新增；`LX_EPOLLONESHOT`(0x40000000) 新增（`LX_EPOLLET` 已有）。
  - `lx_ep_item_t` 增 `uint32 et_last; uint8 disarmed;`。
  - 新增 `lx_ep_peer_state(int32 fd, uint8 *p_hup, uint8 *p_err, uint8 *p_rdhup)` 按端点 kind 判 HUP/ERR/RDHUP。
  - 新增 `lx_ep_item_out(const lx_ep_item_t *it)`：判 disarm → 算 `out`（含 HUP/ERR/RDHUP）→ 按 `EPOLLET` 的 `et_last` 决定是否报。
  - `lx_epoll_ctl` ADD/MOD 初始化/重置 `et_last=0`、`disarmed=0`。
  - `lx_epoll_wait_core` 主循环改调 `lx_ep_item_out`，报告成功后按 `ONESHOT` 置 `disarmed=1`、按 `ET` 置 `et_last=out`（`out==0` 时清 `et_last`）。
  - `lx_ep_any_ready` 改调 `lx_ep_item_out`（只读判定，不改状态）。
- `kernelsrc/tests/test_linux_abi_host.c`（CRLF-pure）：新增 `t_t37()`（SELECT 守卫内、`t_t36` 之后、main 中调用）。
- 判据文档：本文 + `docs/README.md`/`docs/README.en.md`（LF-only）索引 + `docs/Linux二进制100%兼容-口径与路线图.md` §3/§3.1/§3.2/§4/§7 回填。

## 2. 判据（起批前冻结，逐条机械可判）

### 2.1 正向判据

1. **宿主用例全绿**：`t_t37()` 全部断言通过；旧断言原样通过；default/socket/64/fork 四档 checks 只增不减、0 failed；SELECT+FILEMAP 组合档 0 failed。
2. **`EPOLLONESHOT` 基本**：eventfd 写 1 后 watch `EPOLLIN|EPOLLONESHOT`：第一次 `epoll_pwait(0)` 回 1、`events=EPOLLIN`；不读 eventfd 再 wait 回 0；`EPOLL_CTL_MOD`（同 mask）后再 wait 回 1；读空后 MOD 再 wait 回 0。
3. **`EPOLLONESHOT` 的 MOD 重置与多 watch**：两个 watch（一个 oneshot、一个普通 eventfd），一次 wait 回报 2 条；此后 oneshot 项不再报，普通项每次 wait 仍报。
4. **`EPOLLET` 基本**：eventfd 写 1 后 watch `EPOLLIN|EPOLLET`：第一次 wait 回 1（`events=EPOLLIN`）；不读 eventfd 再 wait 回 0；把它读空后 wait 回 0（观察空就绪清 `et_last`）；再写 1 后 wait 回 1。
5. **`EPOLLET` 重复就绪不重复报、事件新增报全量集**：管道写端有数据后 watch 读端 `EPOLLIN|EPOLLET`：第一次 wait 回 1，第二次 wait 回 0；读走数据后再写一批，wait 回 1 仍 `events` 含 `EPOLLIN`。
6. **`EPOLLET` 与 `EPOLLONESHOT` 叠加**：watch `EPOLLIN|EPOLLET|EPOLLONESHOT`：报一次后任何 wait 都回 0；MOD 后先等空就绪再产生就绪可再报（et_last 被 MOD 清 0）。
7. **`EPOLLHUP` 不受关注位约束**：管道读端挂 `EPOLLIN`（无 HUP 位），关闭写端后 wait 返回 1 且 `events` 含 `EPOLLHUP`（同时可含 `EPOLLIN`）；只挂 `EPOLLOUT` 的管道读端在写端全关后也报 `EPOLLHUP`。
8. **`EPOLLERR` 不受关注位约束**：管道写端挂 `EPOLLOUT`，关闭读端后 wait 返回 1 且 `events` 含 `EPOLLERR`。
9. **`EPOLLRDHUP` 受关注位门控**：socketpair(STREAM) 端点 B 关闭后，A 侧 watch `EPOLLIN|EPOLLRDHUP`：wait 返回 1 且 `events` 含 `EPOLLHUP|EPOLLRDHUP`（并含 `EPOLLIN`）；若 A 侧只挂 `EPOLLIN`（无 RDHUP 位）则同一状态下 `events` 含 `EPOLLHUP` 且**不含** `EPOLLRDHUP`。
10. **`EPOLLRDHUP` 的 shutdown 与类型边界**：STREAM socketpair 对端 `shutdown(SHUT_WR)` 后，本端 watch `EPOLLIN|EPOLLRDHUP` 报 `EPOLLRDHUP`（不含 HUP）；DGRAM socketpair 对端关闭后报 `EPOLLHUP` 但不含 `EPOLLRDHUP`（即使关注位含 RDHUP）。
11. **HUP/ERR 在 ET 下也按边沿只报一次**：管道读端写端关闭后挂 `EPOLLIN|EPOLLET`：第一次 wait 报含 HUP，第二次 wait 回 0。
12. **就绪探针一致**：epoll 实例在 ET 边沿已报（未消费）后，对它做 `epoll_pwait(0)` 回 0；对 epoll fd 用 `pselect6`/`ppoll` 探测也报未就绪；管道读端未关写端、未读空时 ET watch 报过后，`pselect6` 对该 epoll fd 不应报可读（与 wait 一致）。
13. **旧语义不回归**：非 ET/ONESHOT 的 `EPOLLIN`/`EPOLLOUT` 仍水平触发；`epoll_ctl` 判序与池上限不变；T3/T36 的 epoll 断言（eventfd/两个 eventfd/timerfd/inotify、`epoll_pwait2`、临时信号掩码、阻塞重放）原样通过。
14. **子门禁（每批快速验证）**：四档宿主构建/用例全绿（socket 档含本批断言）、`linux_abi_gate` 14 passed、`warn_gate` 零告警、`icount_stack_gate` 10 passed；全量 `ci_gate` 与覆盖率门禁按用户指示留长期目标收尾统一跑并回填。

### 2.2 反假绿（坏样本必须被判红）

1. `EPOLLONESHOT` 只记标志不 disarm：判据 2/3/6 第二次 wait 重复报，红。
2. `EPOLLONESHOT` 靠 `EPOLL_CTL_MOD` 不重新 arm：判据 2/6 MOD 后仍回 0，红。
3. `EPOLLET` 仍水平触发：判据 4/5 第二次 wait 重复报，红。
4. `EPOLLET` 永不报（把 `et_last` 一开始就置满）：判据 4/5 第一次 wait 回 0，红。
5. `EPOLLET` 只报增量位而不是完整当前就绪集：判据 4/5 解出 events 缺 IN 位，红。
6. HUP/ERR 仍受关注位约束：判据 7/8 只挂 IN 或 OUT 时收不到 HUP/ERR，红。
7. RDHUP 不受关注位门控：判据 9 第二段只挂 IN 仍报 RDHUP，红。
8. DGRAM/管道乱报 RDHUP：判据 10 DGRAM 报 RDHUP，红。
9. `lx_ep_any_ready` 与 `epoll_wait` 判定不一致（探针忽略 disarm/ET）：判据 12 探针报可读，红。
10. ET 下 HUP 重复报：判据 11 第二次 wait 非 0，红。
11. 把 "out==0 清 et_last" 写成永不清：判据 4/5 读空后再写永不报，红。
12. 未写进用户数组也 disarm/推进 et_last：判据 3 多 watch 截断时少报，红（或用 maxev=0/1 边界验证）。
