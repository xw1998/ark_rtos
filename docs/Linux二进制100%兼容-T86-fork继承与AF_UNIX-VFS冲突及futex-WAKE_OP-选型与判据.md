# T86：fork 继承对象类 fd 与 AF_UNIX 命名路径 VFS 判据 + futex WAKE_OP（选型与判据，起批前冻结）

日期：2026-12-19　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按路线图 §3.2 欠账与 T84 判据 §1.2 边界 1/8，把三类「既往诚实边界」升级为真实现：① fork 子进程继承对象类 fd（eventfd/timerfd/signalfd/epoll/inotify/fanotify/userfaultfd/memfd/pidfd/mq/io_uring/bpf/secmem/perf/landlock/AF_UNIX）与 AF_INET socket、SOCKPAIR 端点，按引用计数共享底层对象、最后一份关闭才回收；② 命名 AF_UNIX 的 bind/connect 与 VFS 路径冲突口径对齐 Linux（bind 已存在路径 → `-EADDRINUSE`、父目录不存在/非目录 → `-ENOENT`/`-ENOTDIR`；connect 到 VFS 已存在但未绑定路径 → `-ECONNREFUSED`）；③ futex 增加 `WAKE_OP`(5)：对 `uaddr2` 原子执行 op 并写回，按比较结果唤醒 `uaddr1`（至多 val 个）与 `uaddr2`（条件为真时至多第 4 参个数）。不伪造跨进程对象共享与 VFS 判定。

## 1. 选型

### 1.1 逐条选型依据（Linux 语义，WSL2 6.18 同源口径）

- **fork 继承 fd**：Linux `copy_files()` 对 fd 表逐项 `fdget` 复制，子进程继承父进程全部非 CLOEXEC 的 fd，共享同一份 `struct file`（对象引用计数 +1）。本批次把 `lx_proc_fork_child` 的「SOCKET/对象类清空」分支改为「保留槽 + 正确加引用」：
  - `LX_FD_SOCKET`：保留槽（net 句柄相同），打开文件描述引用 +1；句柄关闭判断由 `lx_sock_refs` 扫**全部进程槽**（FORK 档），只有最后一份退槽才向 net 层发 CLOSE；进程退出收尸 `lx_sock_close_all` 也只在本槽是该句柄的全局最后引用者时才发 CLOSE。
  - `LX_FD_SOCKPAIR`：保留槽，调用 `lx_sp_end_add(pipe, wr)` 同方向再计一个读者/写者（与 dup 同口径），最后一份关闭才触发对侧 EOF/EPIPE 与对象槽回收。
  - 其余 `lx_obj_kind(kind)` 对象类 fd：保留槽，打开文件描述引用 +1，再 `lx_obj_inc(kind, pipe)`（eventfd/timerfd/signalfd/epoll/inotify/fanotify/userfaultfd/memfd/pidfd/mq/uring/bpf_map/bpf_prog/secmem/perf/landlock/AF_UNIX 各自 refs+1；SOCKPAIR 的 `lx_obj_inc` 为空操作，由上一支单独处理）。
  - 文件/目录/管道：维持既有行为（ofd 引用 +1，管道读写端 +1）。
- **AF_UNIX 与 VFS 冲突**：Linux `unix_bind` 对 pathname 地址做 `kern_path_create`（父目录必须存在且是目录；目标已存在 → `-EADDRINUSE`），抽象名（`sun_path[0]==0`）不落文件系统。本层没有 socket inode 创建能力，不创建 VFS 节点，但 bind/connect 时按 VFS 现有条目做判定：
  - bind 路径（非抽象）：先按当前目录解析成绝对路径；`arkrtos_vfs_app_stat_meta` 命中 → `-EADDRINUSE`；未命中则查父目录：父目录不存在/读不到 → `-ENOENT`，父目录存在但不是目录 → `-ENOTDIR`。
  - connect 路径（非抽象）：`s_unx` 名字表未命中时查 VFS：路径存在（普通文件/目录等非本层 socket 节点）→ `-ECONNREFUSED`；VFS 也没有 → `-ENOENT`。抽象名未命中保持既有 `-ENOENT`（T84 既有行为不回归）。
  - socketpair / 命名 DGRAM 的 bind 走同一 VFS 判定；connect/sendto 名字表未命中沿用既有 `-ENOENT`（DGRAM connect 不改）。
- **futex WAKE_OP(5)**：Linux 编码 `FUTEX_OP(op, oparg, cmp, cmparg) = ((op&0xf)<<28)|((cmp&0xf)<<24)|((oparg&0xfff)<<12)|(cmparg&0xfff)`；`op` 位 3 = `FUTEX_OP_OPARG_SHIFT`（`oparg = 1 << oparg`）；op 码：`SET(0)/ADD(1)/OR(2)/ANDN(3)/XOR(4)`；cmp 码：`FALSE(0)/EQ(1)/NE(2)/LT(3)/LE(4)/GT(5)/GE(6)`。系统调用参数：`a0=uaddr`、`a1=FUTEX_WAKE_OP`、`a2=val`（uaddr 最多唤醒数）、`a3=timeout` 槽复用为 `uaddr2` 最多唤醒数、`a4=uaddr2`、`a5=val3`。语义：读 `uaddr2` 旧值 `cur`，算新值写回 `uaddr2`，按 `cmp(cur, cmparg)`（有符号 32 位比较，cmparg 取低 12 位无符号扩展）决定是否唤醒 `uaddr2` 上至多 `a3` 个等待者；总是唤醒 `uaddr1` 上至多 `val` 个等待者；返回唤醒总数（两键之和）。未知 op/cmp → `-ENOSYS`；`val < 0` 或 `a3 < 0` → `-EINVAL`；`uaddr2` 不可读/不可写 → `-EFAULT`；`uaddr2` 无键 → `-ENOSYS`。

### 1.2 诚实边界

1. **fork 继承的共享对象只有引用计数语义**：AF_INET socket 跨 fork 共享同一 net 句柄，但仍只有「本层进程槽」级别的可见性；net 句柄在 lwIP/服务侧仍是单个 socket 对象，父子同时读写时的并发语义由服务任务串行化，不声称完整 Linux 套接字锁语义。
2. **io_uring / fanotify / userfaultfd 等任务绑定对象**：fork 继承后子进程持有同一对象引用（关闭按引用计数、最后一份归还），但这些对象内部的 submitter/owner 字段仍按既有单任务假设工作；本批只保证 fd 表继承与引用计数平衡，不扩展为多任务并发提交。fanotify watch、epoll 关注项仍按 fd 号（子进程 fd 号相同，继承后可用）。
3. **F_SETOWN / 信号归属**：继承的 fd 的 O_ASYNC owner 是打开文件描述字段（ofd 共享），子进程关闭副本不改写父进程；SIGIO 投递仍按既有 owner 口径，不新增按进程路由。
4. **AF_UNIX 不创建 VFS socket inode**：bind 成功不产生 VFS 文件，`stat`/`ls` 看不到该路径，`unlinkat` 仍通过既有命名 socket 摘除路径处理（VFS 删除语义边界维持 T84 口径）；冲突判定只检查 bind/connect 时刻 VFS 的既有条目，不声称与 VFS 命名空间原子互斥。并发 bind 同一路径的互斥由 `s_unx` 表顺序判定保证。
5. **相对路径解析依赖当前进程 cwd**：bind/connect 的 pathname 地址经 `lx_dirfd_check(AT_FDCWD)` 归一成绝对路径后再查 VFS，与 T84 存储原始名字口径并存（`getsockname` 仍回用户给的原始名字）。
6. **futex WAKE_OP 仅支持既有 futex 键窗口**：键仍为「物理帧 + 页内偏移」，窗口外/未驻留页 → `-ENOSYS`；不支持 `FUTEX_CLOCK_REALTIME` 等其他旗标组合（带非 WAIT_BITSET 的 CLOCK_REALTIME 仍 `-ENOSYS`）；`uaddr2` 写入为 copy_from_user → 计算 → copy_to_user 非原子 RMW（单核临界区外无并发用户态，文档如实说明）。
7. **宿主桩与真机差异**：宿主测试的 VFS `arkrtos_vfs_app_stat_meta` 是全局返回码桩，本批为 T86 增加按路径规则表（规则路径 → rc/mode），不改变既有默认路径；真实 VFS 上绑定成功仍取决于实际目录存在。socket net 层在宿主是记录调用型桩，跨进程关闭只验证「何时发 CLOSE」而非 lwIP 真关闭。

## 2. 判据（正向 + 反假绿）

1. **fork 继承对象类 fd（FORK 档）**：父进程创建 eventfd/timerfd/signalfd/epoll/memfd/pidfd/mq/io_uring/landlock/AF_UNIX fd，fork 子进程后子进程 fd 号相同且仍是同类对象；父进程 close 后子进程仍可用（如 eventfd read/write、memfd 读写）；子进程退出/关闭后最后引用归还（对象槽 `used` 归零或回到可用状态）；父子各关闭一份时只归还对应引用，不提前回收。
2. **fork 继承管道/SOCKPAIR/普通文件**：既有管道/文件继承行为不回归；SOCKPAIR 继承后父关一端、子端仍能读写对侧，最后两端都关才对侧 EOF/EPIPE。
3. **fork 继承 AF_INET socket（SOCKET 档）**：父 socket(fd) fork 后子进程 fd 表保留 socket；`lx_sock_close` 引用判断跨进程扫描：父 close 后子进程仍持有（不向 net 发 CLOSE），子 close 时才是最后一份并发 CLOSE；子进程 `on_task_exit` 时若父仍持有则 `lx_sock_close_all` 不发 CLOSE；父退出后子仍持有同样不误关。
4. **AF_UNIX bind VFS 冲突**：路径在 VFS 已存在 → `-EADDRINUSE`（不占 `s_unx` 槽）；父目录不存在 → `-ENOENT`；父路径存在但非目录 → `-ENOTDIR`；父目录存在且目标不存在 → bind 成功；抽象名跳过 VFS 判定仍成功；DGRAM/SOCKPAIR bind 走同一判定。
5. **AF_UNIX connect VFS 判定**：未绑定名字且 VFS 存在普通文件/目录 → `-ECONNREFUSED`；VFS 也不存在 → `-ENOENT`；已绑定未监听/已关闭 → 既有 `-ECONNREFUSED` 不回归；抽象名未命中仍 `-ENOENT`。
6. **futex WAKE_OP**：op=SET/ADD/OR/ANDN/XOR 对 `uaddr2` 的写回结果正确（含 `OPARG_SHIFT` 位）；cmp 各条件（FALSE/EQ/NE/LT/LE/GT/GE）决定是否唤醒 `uaddr2` 等待者；`uaddr1` 唤醒数受 val 限制、`uaddr2` 受第 4 参限制，返回总数；无等待者时仍完成 `uaddr2` 写回并返回 0；负 val/第 4 参 → `-EINVAL`；未知 op/cmp → `-ENOSYS`；坏 `uaddr2` 指针 → `-EFAULT`；`uaddr2` 无键 → `-ENOSYS`。
7. **反假绿**：fork 继承用例断言「子进程槽确实有该 fd 且 read/write/close 行为真实发生」而非只看返回值；跨进程 socket 关闭断言 net 桩 CLOSE 调用次数与时机；VFS 冲突用例断言 `s_unx` 名字表未被占用（后续绑定同路径可成功）；WAKE_OP 用例断言 `uaddr2` 内存值被改写与目标任务唤醒记录。
8. **不造假与最小改动 / 构建门禁 / 文档**：只改 `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` 与文档；不动 `tools/coverage_gate.py` 与基线（97.60，禁 `--update`）；不碰 17 个用户 WIP；八档宿主 0 failed、0 告警；三门禁 + 13 档覆盖率并集 + 全量 `ci_gate.py --jobs 8 --timeout 2400` 统一跑；判据文档（CRLF）+ README（LF）+ 路线图/已知限制/§4 回填；逐文件 `git add`、提交推送 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：
  - `lx_proc_fork_child`：删除 SOCKET/对象类清空分支，改为 SOCKET 保留槽 + ofd 引用、SOCKPAIR 保留槽 + `lx_sp_end_add` + ofd 引用、对象类保留槽 + `lx_obj_inc` + ofd 引用。
  - `lx_sock_refs`：FORK 档扫描全部进程槽；`lx_sock_close_all` 跳过仍有其它进程槽引用的句柄。
  - `lx_unx_bind` / `lx_unx_connect`：接入 VFS 路径检查助手（`lx_unx_vfs_check` 等），绑定/连接错误码对齐判据 4/5。
  - `lx_futex`：新增 `LX_FUTEX_WAKE_OP` 常量与分派，支持 op/cmp 编码、`uaddr2` 读改写与双键唤醒。
- `kernelsrc/tests/test_linux_abi_host.c`：宿主 VFS 桩增加按路径规则注入（供 T86 使用，默认不改既有行为）；`t84_reset` 在 T86 口径下设置默认路径不存在与根目录存在；新增 `t_t86` 及子函数覆盖判据 1–7，`main` 在 `t_t85(&c);` 后接线。
- 路线图 `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`/`.en.md`、ABI 文档 futex 行订正与本判据文档 §4 回填（待统一门禁后填读数）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现与测试落地

- 生产（`kernelsrc/src/arkrtos_linux_abi.c`）：
  - `lx_proc_fork_child`（约 13530–13586 行）：删掉「SOCKET/对象类 fd 清空」分支，改为按 Linux `copy_files()` 语义保留槽位并加引用——`LX_FD_SOCKET` 保留槽 + `lx_ofd_ref_by_idx`（13538–13545）；`LX_FD_SOCKPAIR` 保留槽 + `lx_ofd_ref_by_idx` + `lx_sp_end_add(pipe, wr)` 同方向再计一个读者/写者（13546–13554）；`lx_obj_kind(kind) != 0` 的对象类 fd（eventfd/timerfd/signalfd/epoll/inotify/fanotify/userfaultfd/memfd/pidfd/mq/io_uring/bpf/secmem/perf/landlock/AF_UNIX）保留槽 + `lx_ofd_ref_by_idx` + `lx_obj_inc(kind, pipe)`（13555–13563）；文件/目录/管道维持既有继承逻辑。
  - `lx_sock_refs`（约 5300–5335 行）：FORK 档（`ARKRTOS_USE_LINUX_FORK == 1`）扫描**全部进程槽**，只有最后一份引用退槽才认为句柄可关闭；`lx_sock_close_all`（约 13392–13443 行）同理只在本槽是该 net 句柄全局最后引用者时发 CLOSE。
  - AF_UNIX VFS 判定：新增 `lx_path_normalize` 与 `lx_unx_vfs_resolve`/`lx_unx_vfs_bind_chk`/`lx_unx_vfs_conn_chk`（约 12100–12210 行），`lx_unx_bind`（12226/12260 行两处）与 `lx_unx_connect`（12412–12414 行）接入；bind 已存在路径 → `-EADDRINUSE`（不占 `s_unx` 槽）、父目录不存在 → `-ENOENT`、父路径非目录 → `-ENOTDIR`；connect 名字表未命中且 VFS 存在路径 → `-ECONNREFUSED`、VFS 也无 → `-ENOENT`；抽象名跳过 VFS 判定。
  - `lx_futex`（约 25509–25583 行）：新增 `LX_FUTEX_WAKE_OP`(5) 与 `FUTEX_OP` 编码常量（974–991 行），解析 `val3` 的 op 0..4 / cmp 0..6 / `OPARG_SHIFT`，按 `copy_from_user` → 计算 → `copy_to_user` 对 `uaddr2` 读-改-写，按有符号 32 位比较结果唤醒 `uaddr2` 至多第 4 参个等待者并总是唤醒 `uaddr1` 至多 `val` 个，返回唤醒总数；未知 op/cmp 或 `uaddr2` 无键 → `-ENOSYS`，负 val/第 4 参 → `-EINVAL`，坏 `uaddr2` → `-EFAULT`。
- 测试（`kernelsrc/tests/test_linux_abi_host.c`）：
  - 宿主 VFS 桩新增按路径规则表 `stub_stat_rule_add()`/`stub_stat_rule_clear()`（`STUB_STAT_RULES = 4`，规则表为空时保持既有默认行为），T86 用例用规则表构造「路径已存在 / 父目录存在且是目录 / 父路径是普通文件 / 不存在」四种 VFS 状态。
  - 新增 `t_t86` 及子函数（`#if ARKRTOS_LINUX_ABI_ARM_EABI != 1`，`main` 在 `t_t85(&c);` 后接线）：FORK 档 `t86_fork_core`（`t86_fork_pipe`/`t86_fork_memfd`/`t86_fork_pidfd`/`t86_fork_mq`/`t86_fork_uring`/`t86_fork_landlock`/`t86_fork_uffd`）；FORK+SOCKET 档 `t86_fork_pipe`/`t86_fork_sockpair`/`t86_fork_afinet`；FORK+SELECT 档 `t86_fork_events`（eventfd/timerfd/signalfd）；SOCKET 档 `t86_unx_vfs`（K1–K8：bind 冲突/父目录缺失/非目录/可落路径/抽象名/DGRAM/SOCKPAIR 同一判定、connect VFS 区分 `-ECONNREFUSED`/`-ENOENT`/抽象名、cwd 归一化）；FUTEX 档 `t86_futex_wake_op`（L1–L8：op SET/ADD/OR/ANDN/XOR、`OPARG_SHIFT`、cmp 十组含 `0xFFFFFFFF` 有符号比较、双键唤醒数与返回总数、无等待者仍写回、`-EINVAL`/`-ENOSYS`/`-EFAULT`）。
  - 本轮修复组合档编译期暴露的 4 处 T86 测试调用参数错误（`sock_run` 1 处多传一个 `0UL`、`signalfd4` 3 处 `call` 多传 1 个参数值），并把测试文件内 56 行 `\r\r\n` 双 CR 行尾归一回 CRLF（内容不变；修复后 `format_gate` 739 文件 F1–F4 全清）。
  - 宿主 13 档统一重跑（全部 rc=0、0 failed、0 告警）：linuxabi **12502** / linuxabi64 **12695** / linuxabi64sock **19622** / linuxabifilemap **12944** / linuxabiselect **15862** / linuxabisocket **20180** / linuxabisched **12625** / linuxabiarm **124**（ARM-HOST） / linuxabiarmfilemap **124**（ARM-HOST） / linuxabisigio **12690** / linuxabifutex **13568** / linuxabifork **13552** / linuxabioff 0 failed（LINUX-ABI HOST OFF OK）。相对 T85：socket 20142→20180（+38）、fork 13443→13552（+109，新增 fork 继承与组合断言）。
  - 组合档补充验证（13 标准档无 FORK+SOCKET 联合档）：用 linuxabisocket 与 linuxabifork 的 defs 去重合成编译临时组合档（放在工作区外的临时目录），T86 用例 0 FAIL（`t86_fork_sockpair`/`t86_fork_afinet`/`t86_fork_events`/`t86_unx_vfs` 等全过）；组合档 `--coverage` 构建 + gcov 显示 `lx_proc_fork_child` 的 13549–13551 各命中 2 次。该组合档不是标准档，另有 123 条既有 T62–T84 用例在本组合配置下的假设冲突 FAIL（如无任务身份时 shutdown 期望 `-ENOSYS` 等），非 T86 引入，不计入三门禁读数。

### 4.2 门禁与覆盖率

- `linux_abi_gate.py`：14 passed / 0 failed（LINUX-ABI-GATE OK）；其中 QEMU LA64 档沿用既有 15 条 check，T86 的 WAKE_OP 由宿主 FUTEX 档断言覆盖。
- `warn_gate.py`：322 TU 零告警（WARN-GATE OK）。
- `icount_stack_gate.py`：10 passed / 0 failed（ICOUNT-STACK-GATE OK）。
- `coverage_gate.py --jobs 8`：OK（83 个模块均不低于基线，`arkrtos_linux_abi` 显示 97.88%；基线 97.60 不变、未 `--update`、未改 `tools/coverage_gate.py`）。
- 13 档并集（`collect_t78_cov.py` + `analyze_t78_cov.py`，12 有效档 + linuxabioff 无覆盖）：**97.8719%**（21845/22320，未覆盖 **475** 行，源文件 52360 行）。对照 T85 的 97.8760%（21750/22222，未覆盖 472）：T86 新增可执行行 98 行，其中 95 行被 13 档覆盖、3 行结构性不可达（§4.3）；剩余 472 行 = T82 判据 §4.3 的 446 行平移 + T83 判据 §4.3 的 10 行平移 + T84 判据 §4.3 的 16 行平移（T85 新增 0 未覆盖）。
- 全量 `ci_gate.py --jobs 8 --timeout 2400`：142 passed / 1 failed / 0 skipped（仅 `api-doc` 失败：17 个用户 WIP 导致 `docs/api/Ark RTOS API参考.md` stale，既有预期失败不提交；其余 142 项含 `linux-abi-host`/`warn-clean`/`coverage-host`/`icount-stack`/`doc-index`/`format` 全过）。

### 4.3 本批新增未覆盖行清单与结构性证据

T86 新增代码剩余未覆盖 3 行（行号以当前 `kernelsrc/src/arkrtos_linux_abi.c` 为准，与 `cov_t78_uncovered.txt` 交叉核对一致）：

| 行号 | 代码 | 结构性不可达证据 |
|------|------|------------------|
| 13549 | `lx_ofd_ref_by_idx(s_proc[slot].fd[i].ofdi);` | 13 个标准档没有 FORK+SOCKET 联合档：该分支只在 `ARKRTOS_USE_LINUX_FORK == 1` 且 `ARKRTOS_USE_LINUX_SOCKET == 1` 时编入，而 linuxabifork 不开 SOCKET、linuxabisocket/linuxabi64sock 不开 FORK。已用临时组合档验证：T86 用例 0 FAIL，组合档 gcov 中本行命中 2 次（§4.1）。 |
| 13550 | `lx_sp_end_add(s_proc[slot].fd[i].pipe, s_proc[slot].fd[i].wr);` | 同 13549，`LX_FD_SOCKPAIR` 继承分支，标准档配置结构性缺组合档。 |
| 13551 | `continue;` | 同 13549。 |

其余 472 行不属本批新增：沿用 T82 判据 §4.3（446 行）、T83 判据 §4.3（10 行）、T84 判据 §4.3（16 行）清单随行号平移，逐行证据见对应文档；其中 13574（`lx_proc_fork_child` 管道 `pi < 0 || ... || s_pipe[pi].used == 0` 守卫 `continue`）为 T85 既有未覆盖守卫行，随清单平移，非本批新增。

### 4.4 与 WSL 差异/订正

- **§1.1 口径订正（不改 §2 判据数值）**：§1.1 所写「socketpair / 命名 DGRAM 的 bind 走同一 VFS 判定」按 T84 口径明确为：匿名 socketpair（无名字绑定）`bind` 仍按 T84 行为 `-ENOTSOCK`；命名 DGRAM（经 `socket(AF_UNIX, SOCK_DGRAM)` 创建、底层为 `LX_FD_SOCKPAIR` 端点且可带名字）的 `bind` 走同一 VFS 判定。K6 用例按该口径断言。
- **fork 共享语义**：本层按引用计数共享底层对象与 net 句柄，父子同时读写时的并发由服务任务串行化，不声称完整 Linux 套接字锁（§1.2 边界 1）。
- **任务绑定对象**：io_uring/fanotify/userfaultfd 继承后共享同一对象引用与关闭计数，但 submitter/owner 字段仍是单任务假设（§1.2 边界 2）。
- **AF_UNIX 与 VFS**：不创建 VFS socket inode，冲突判定只检查 bind/connect 时刻 VFS 的既有条目，不做与 VFS 的原子互斥；并发 bind 同一路径由 `s_unx` 表顺序判定保证（§1.2 边界 4）。
- **WAKE_OP**：`uaddr2` 读-改-写为 `copy_from_user` → 计算 → `copy_to_user` 的非原子 RMW；键仍限 futex 键窗口；不支持 `FUTEX_CLOCK_REALTIME` 超时（§1.2 边界 6）。
- **宿主桩**：VFS 为按路径规则表桩（`STUB_STAT_RULES = 4`），net 层为记录调用型桩，只验证何时发 CLOSE 而非 lwIP 真关闭（§1.2 边界 7）。
