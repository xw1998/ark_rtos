# T83：io_uring 读写接入非寻址对象（选型与判据，起批前冻结）

日期：2026-12-19　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按路线图 §3.2，把 io_uring 的 READ/WRITE/READV/WRITEV 从「只认 regular file/memfd」扩展到非寻址对象：**pipe、socketpair（STREAM/DGRAM/SEQPACKET）、eventfd、timerfd、signalfd**。向量读写按对象类型分别实现「字节流一次性读+散布」「报文整条 PEEK+散布+消费」「定长对象（8/128 字节）取走+散布」「报文拼接 / 字节流逐段续写」；阻塞沿用 T62 的同步内联重放（`LX_RET_RETRY`）。语义依据 WSL2 Ubuntu 24.04（6.18.58.1-microsoft-standard-WSL2）探针实测；`READV_FIXED`/`WRITEV_FIXED` 的 T71 冻结口径（FILE/MEMFD 之外 `-EOPNOTSUPP`）不动。

## 1. 选型

### 1.1 逐条选型依据（WSL 6.18 探针实测）

- **pipe**（`pipe2` 后 io_uring READ/WRITE/READV/WRITEV）：
  - READ/WRITE **忽略 `off`**（off=0/1/123/`~0` 均成功）；`addr=0` 且数据就绪 → `-EFAULT`；`len==0`（含 `addr=0`）→ 0；方向错用（写端读 / 读端写）→ `-EBADF(-9)`；无读者写 → `-EPIPE(-32)`；写端全关后读 → 0（EOF）；空 pipe 阻塞/非阻塞在 Linux 下均为 PENDING（io_uring arm poll）。
  - READV：3×2 段读 6 字节可用 → 6；2×2 段读 6 字节 → 4（短读，剩 2 字节留管道）；**2+2 段读 2 字节可用（阻塞 fd）→ 立即返回 2（短读，不阻塞）**；2+2 段读 1 字节 → 1；单段零长空 pipe → 0 立即；`cnt=0` → 0；坏 iovec 数组指针 → `-EFAULT`。**结论：字节流向量读必须「一次性读取当前可用量（≤total）再散布」，不能逐段循环阻塞。**
- **eventfd**：READ `len<8` → `-EINVAL`（即使有计数）；`len>=8` 取走计数写 8 字节返回 8；READV 总长 `<8` → `-EINVAL`（空计数时也先判 EINVAL）；总长 `>=8` 散布 8 字节返回 8；`READV cnt=0` → 0；`READV` 坏 iovec 数组指针且 total=8 → `-EFAULT`；WRITE 必须 `len==8` 否则 `-EINVAL`，`off` 忽略，`ua=0` → `-EFAULT`；**WRITEV 一律 `-EINVAL`（`cnt=0` 时 → 0）**；空计数阻塞/非阻塞在 Linux 下均为 PENDING。
- **timerfd / signalfd**：READ 就绪时 timerfd `len>=8` 写 8 返回 8、`<8` → `-EINVAL`；signalfd `len>=128` 写 128 返回 128、`<128` → `-EINVAL`；READV 总长 8/128 散布返回 8/128；WRITE 一律 `-EINVAL`（timerfd `len=8` → `-22`）；timerfd `WRITEV cnt=0` → `-EINVAL`；空读 PENDING。
- **socketpair**：`off` 非 0 且非 `~0`（含 `off=1`、`off=5`）→ `-ESPIPE(-29)`；`off=0` 或 `~0` 成功。STREAM READV 正常短读；`cnt=0` → 0；空读 PENDING。DGRAM/SEQPACKET：READ 整条消息、`len` 小于消息时截断并丢弃余下（整条消费）；`len=0` → 0 不消费；READV 2+2 读 5 字节消息 → 返回 4 且整条消费丢弃余下；READV 2+2+2 读 5 → 5；READV 2+4 读 6 → 6；两条消息(5,6) READV 3+3 → 每次只取一条、返回 `min(msg_len, total)`；READV 零长 iov 单独 → 0 不消费；WRITEV 2+2 → 4；WRITE `len=0` → 0；DGRAM WRITE `addr=0` → `-EFAULT`；DGRAM WRITE `len=200000` 有效缓冲 → 200000（本层仍按 `LX_PIPE_BUF=256` 限 `-EMSGSIZE`）；坏 buf → `-EFAULT`。
- **regular file / memfd**：T52/T71 既有行为不变。

### 1.2 诚实边界

1. **阻塞模型沿用 T62 同步内联**：阻塞对象空读/满写经 `LX_RET_RETRY` 由 `io_uring_enter` 整条重放，`O_NONBLOCK` 立即 `-EAGAIN`。Linux 下空 pipe/eventfd 在 io_uring 里 arm poll 变 PENDING、数据到达后才写 CQE；本层重放期间不写 CQE（同 T62 边界），不假装异步 poll arm。
2. **不接的对象**：net socket、inotify、fanotify、userfaultfd、epoll、pidfd、perf、bpf、seccomp 等 READ/WRITE/READV/WRITEV 继续 `-EOPNOTSUPP`；`READV_FIXED`/`WRITEV_FIXED` 继续只认 FILE/MEMFD（T71 冻结不变）。
3. **向量读散布失败**：pipe/STREAM 向量读先把当前可用量取进内核缓冲（≤256 字节）再散布，若 `copy_to_user` 半路失败，已从对象取走的字节不退回（与 T47/T48 AIO 口径一致）；坏 iovec 数组指针在取走前校验 → `-EFAULT` 且不消费。DGRAM/SEQPACKET 向量读先 `MSG_PEEK` 再散布，散布失败时消息仍留在队列（不消费）。
4. **报文上限**：DGRAM/SEQPACKET 单条消息仍受 `LX_PIPE_BUF=256` 限制，WRITEV 总长超限 → `-EMSGSIZE`（Linux 允许更大报文，边界同 syscall 层）。
5. **eventfd 向量读**：8 字节按小端铺到各段；散布失败按现有单次读口径还原计数（semaphore `count++`，否则还原原计数）。
6. **timerfd/signalfd 向量读**：取走语义与 T48 一致——先出队再拷贝，`copy_to_user` 失败不还回。
7. **固定文件（IOSQE_FIXED_FILE）**：READ/WRITE/READV/WRITEV 通过 `lx_fd_t` 快照支持对象（`O_NONBLOCK` 按快照判；ET edge consume 传 `idx=-1` 跳过，与 T62 socketpair 一致）；`READV_FIXED`/`WRITEV_FIXED` 对对象继续 `-EOPNOTSUPP`（T71 断言不回归）；`READ_FIXED`/`WRITE_FIXED` 经 `lx_uring_rw` 自动支持对象。
8. **`off` 规则**：pipe/eventfd/timerfd/signalfd 忽略 `off`；socketpair 探针口径 `off!=0 && off!=~0` → `-ESPIPE`；FILE/MEMFD 保持旧语义。
9. **向量写跨重放进度**：仅阻塞字节流写（pipe / STREAM socketpair）按 `user_data+opcode+fd+off+addr+len` 匹配上一轮重放，记录「已完整写完的整段字节数」（skip），重放跳过已完整段，当前段靠对象原语自身的 `lx_pipe_resume` 续写；DGRAM/SEQPACKET 与定长对象要么一次完成、要么整段重放，不记进度。
10. **档位**：eventfd/timerfd/signalfd 只在 `ARKRTOS_USE_LINUX_SELECT=1` 档编入（与 syscall 相同）；其它档这些 fd kind 不可创建，io_uring 分支如实 `-EOPNOTSUPP`。

## 2. 判据（正向 + 反假绿）

1. **READ/WRITE 分派**：pipe 读端读/写端写、socketpair 读/写、eventfd 读/写、timerfd READ、signalfd READ 成功返回字节数；方向错用（pipe 写端 READ、读端 WRITE）→ `-EBADF`；timerfd/signalfd WRITE → `-EINVAL`；其余对象（inotify/fanotify/userfaultfd/epoll/pidfd 等）仍 `-EOPNOTSUPP`；FILE/MEMFD 旧行为逐项回归不变。
2. **pipe 语义**：READ/WRITE 忽略 `off`（off=123 成功）；READ `len==0` → 0（`addr=0` 也 0）；`addr=0` 且有数据 → `-EFAULT`；空 pipe 阻塞 fd → 重放挂起（PENDING）、`O_NONBLOCK` → `-EAGAIN`；写端全关后 READ → 0（EOF）；读端全关后 WRITE → `-EPIPE` 且 SIGPIPE 待投递；满管道 `O_NONBLOCK` 写 → `-EAGAIN`。
3. **pipe READV**：3×2 段读 6 字节 → 6 且内容按段序铺好；2×2 段读 6 字节 → 4（剩 2 字节留在管道）；2+2 段读 2 字节（阻塞 fd）→ 立即 2 不挂起；`cnt=0` → 0；坏 iovec 数组指针 → `-EFAULT` 且不消费；零长段跳过。
4. **eventfd**：READ `len<8` → `-EINVAL`；`len>=8` 取走 8 返回 8（计数清零或 semaphore 减 1）；READV 总长 `<8` → `-EINVAL`（空计数也先 EINVAL）；总长 `>=8` 散布 8 返回 8；`READV cnt=0` → 0；坏 iovec 指针 total=8 → `-EFAULT`；WRITE `len!=8` → `-EINVAL`；WRITE 忽略 `off`；WRITE `ua=0` → `-EFAULT`；`WRITEV cnt=0` → 0，非零 → `-EINVAL`；空计数阻塞 → PENDING、`O_NONBLOCK` → `-EAGAIN`；溢出阻塞/非阻塞保持原口径。
5. **timerfd/signalfd**：timerfd READ `len>=8` 到期返回 8 且值等于到期次数；`len<8` → `-EINVAL`；READV 总长 8 散布返回 8；空阻塞 PENDING / `O_NONBLOCK` → `-EAGAIN`；WRITE 与 WRITEV（含 `cnt=0`）→ `-EINVAL`。signalfd READ `len>=128` 取走最小号信号返回 128、`info[0]=signo`；`len<128` → `-EINVAL`；READV 散布 128；空阻塞 PENDING；WRITE/WRITEV → `-EINVAL`。
6. **socketpair**：`off` 非 0 且非 `~0` → `-ESPIPE`（READ/WRITE/READV/WRITEV 都判）；`off=0` 或 `~0` 成功；STREAM READV 正常短读；`cnt=0` → 0；DGRAM/SEQPACKET READV：2+2 读 5 字节消息 → 4 且整条消费（再读拿到下一条）；2+2+2 读 5 → 5；零长 iov 单独 → 0 不消费；READ `len=0` → 0 不消费；WRITEV 2+2 → 4 且对端读到 "abcd"；DGRAM WRITE `addr=0` → `-EFAULT`；DGRAM WRITEV 总长 >256 → `-EMSGSIZE`；空读阻塞 PENDING。
7. **阻塞与重放**：阻塞 fd 的 pipe 空读、pipe 满写（跨重放续写不重复）、STREAM 写跨重放、socketpair 空读、pipe/WRITEV 跨重放（第一段写完第二段阻塞，重放不重复写第一段，最终返回值为全部字节）都走 `LX_RET_RETRY`（不写 a0、登记 sleep 1 次）；`g_restart_rc=0` 下重放一轮完成并返回正确累计；`O_NONBLOCK` 立即 `-EAGAIN` 不登记。
8. **SCM 同步**：socketpair 写成功走 `lx_sp_scm_record`（SO_PASSCRED 时对端 recvmsg 能拿到凭证）；读成功走 `lx_sp_scm_discard`（报文型按整条消费）。
9. **固定文件**：注册 pipe 读端/eventfd 为固定文件后 READ/READV 走对象（非阻塞按快照判）；固定文件 READV_FIXED 对 pipe 仍 `-EOPNOTSUPP`（T71 冻结断言不回归）。
10. **反假绿**：每个成功用例同时断言对象侧状态变化（管道剩余字节、计数清零、消息出队、信号被取走），负例断言对象状态未变；不伪造返回值。
11. **不造假与最小改动**：只改 `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` 与文档；不改 `tools/coverage_gate.py` 与基线、禁 `--update`、不删/注释未覆盖行；不碰 17 个用户 WIP。
12. **构建与门禁**：八档宿主构建/运行 0 failed、0 告警；`linux_abi_gate`、`warn_gate`、`icount_stack_gate`、`coverage_gate.py --jobs 8` 通过（基线 97.60 只升不降、未 `--update`）；13 档并集覆盖率重采并记录，新增未覆盖行给出可达用例或结构性证据。
13. **全量门禁**：T83–T85 全部功能做完后统一跑 `ci_gate.py --jobs 8 --timeout 2400`。
14. **文档与提交**：本判据文档（CRLF）+ `docs/README.md`/`docs/README.en.md`（LF）+ 路线图/已知限制/判据文档 §4 回填；逐文件 `git add`（禁 `-A`/`.`），一次提交推送 `origin master`，不逐批停。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_uring_t` 增 T83 向量写进度字段（`objw_*`）；`lx_pipe_read_ex`/`lx_pipe_write_ex`（基于 `lx_fd_t` 判 `O_NONBLOCK`，`idx<0` 跳过 edge consume，支持 `kbuf`）；`lx_evfd_take_f`/`lx_evfd_read_f`/`lx_evfd_write_f`、`lx_tfd_take_f`/`lx_tfd_read_f`、`lx_sfd_take_f`/`lx_sfd_read_f`；`lx_uring_obj_rw`/`lx_uring_obj_rwv` 对象分派与 iovec 校验/散布/拼接助手；`lx_uring_rw`/`lx_uring_rwv` 接入对象分支；`lx_uring_exec` 的 READ/WRITE/READV/WRITEV/READ_FIXED/WRITE_FIXED 分支传 `p_ctx`/非固定 `idx`/`user_data`。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t83` 及子函数（`t83_*`，按档位守卫 `#if`，`main` 在 `t_t82(&c);` 之后接线 `t_t83(&c);`）。
- 路线图 `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`、本判据文档 §4 回填。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现与测试落地

- 生产（`kernelsrc/src/arkrtos_linux_abi.c`）：`lx_uring_t` 增 `objw_*` 向量写跨重放进度；`lx_pipe_read_ex`/`lx_pipe_write_ex` 基于 `lx_fd_t` 判 `O_NONBLOCK`、`idx<0` 跳过 edge consume、支持内核缓冲；`lx_evfd_take_f`/`lx_evfd_read_f`/`lx_evfd_write_f`、`lx_tfd_take_f`/`lx_tfd_read_f`、`lx_sfd_take_f`/`lx_sfd_read_f`；`lx_uring_iov_total`/`lx_uring_gather`/`lx_uring_scatter` 做 iovec 预检、拼接与散布；`lx_uring_obj_rw`/`lx_uring_obj_rwv` 按 fd kind 分派（pipe / socketpair STREAM·DGRAM·SEQPACKET / eventfd / timerfd / signalfd，其余 `-EOPNOTSUPP`）；`lx_uring_rw`/`lx_uring_rwv` 接入对象分支；`lx_uring_exec` 的 READ/WRITE/READV/WRITEV/READ_FIXED/WRITE_FIXED 分支透传 `p_ctx`/`idx`/`user_data`。
- 测试（`kernelsrc/tests/test_linux_abi_host.c`）：新增 `t_t83` 及子函数（`t83_pipe_basic`/`t83_fixed`/`t83_pipe_block`/`t83_evfd`/`t83_tfd_sfd`/`t83_sockpair`/`t83_extra`），按档位宏守卫，`main` 在 `t_t82(&c);` 后接线 `t_t83(&c);`；§2 判据 1–10 逐条落断言。补测覆盖的可达边界：pipe READV 全零/非阻塞空读/WRITEV 短写 256/第二段 `-EAGAIN` 回已写 256；STREAM READV `off=5` `-ESPIPE`、`cnt=0`、坏 uvec `-EFAULT`、全零、坏目标址 `-EFAULT`；STREAM 非阻塞空 READV `-EAGAIN`、WRITEV 第二段满短写 256、预填后短写 56、SO_PASSCRED 写满队列第 5 次 `-EAGAIN`、WRITEV 5 段第 5 段 SCM 满 `-EAGAIN`；DGRAM WRITEV 首段零长、非阻塞满队列 `-EAGAIN`、非阻塞空 READV `-EAGAIN`、零长报文消费、`SHUT_WR` 后 EOF；epoll fd 的 READ/WRITE/READV/WRITEV `-EOPNOTSUPP`；eventfd 非阻塞空 READV `-EAGAIN`；timerfd/signalfd 坏 uvec `-EFAULT`；阻塞 timerfd READV 遇未屏蔽挂起信号 `-EINTR`、端口不可重放 `-EAGAIN` 且不睡；阻塞态（`t83_pipe_block`）补 STREAM 空 READV、DGRAM 满队列 WRITEV、DGRAM 空 READV 的 push→pending→对端动作→重放 CQE 路径。
- 八档宿主结果（0 failed、0 告警）：default **12502** / socket **19299** / 64 **18741** / combo **19754** / fork **13351** / sigio **12502** / sigio_socket **19487** / sigio_64 **18929** checks。

### 4.2 门禁与覆盖率

- `linux_abi_gate.py`：14 passed / 0 failed（LINUX-ABI-GATE OK）。
- `warn_gate.py`：322 TU 零告警（WARN-GATE OK）。
- `icount_stack_gate.py`：10 passed / 0 failed（ICOUNT-STACK-GATE OK）。
- `coverage_gate.py --jobs 8`：OK（83 个模块均不低于基线，`arkrtos_linux_abi` 显示 97.88%；基线 97.60 不变、未 `--update`、未改 `tools/coverage_gate.py`）。
- 13 档并集（`collect_t78_cov.py` + `analyze_t78_cov.py`）：**97.8788%**（21087/21544，未覆盖 **457** 行）；T83 落地前为 97.7302%（21055/21544，未覆盖 489 行），本批补测覆盖 32 行。T83 新增未覆盖行 10 行全部为结构性防御行（§4.3），其余 447 行为 T82 及更早批既有未覆盖行清单随行号平移。
- 全量 `ci_gate.py --jobs 8 --timeout 2400` 按用户指示留 T83–T85 全部功能完成后统一跑（§2 判据 13）。

### 4.3 新增未覆盖行清单与结构性证据

T83 新增代码剩余未覆盖 10 行（行号以当前 `kernelsrc/src/arkrtos_linux_abi.c` 为准）：

| 行号 | 代码 | 结构性不可达证据 |
|------|------|------------------|
| 29351 | `lx_uring_obj_rw` socketpair 分支 `return -LX_EBADF;` | 守卫 `(sp >= LX_SP_MAX) || (s_sp[sp].used == 0u) || (ep > 1u)`：`lx_uring_pick_file` 返回的 `LX_FD_SOCKPAIR` fd 由 `lx_sp_create` 建立，`f->pipe` 必在 `s_sp[]` 有效槽内、`f->wr ∈ {0,1}`，fd 存活期间对象槽不释放，fd 表无损坏路径可触发。 |
| 29552 | `lx_uring_obj_rwv` socketpair 分支 `return -LX_EBADF;` | 同上，同一 fd 表不变式。 |
| 29676 | DGRAM/SEQPACKET WRITEV `lx_sp_scm_record` 失败 `return pr;` | `lx_sp_scm_record` 仅在 `SO_PASSCRED` 置位且 SCM 队列满（`LX_SP_SCM_MAX=4`）时返回 `-EAGAIN`；DGRAM/SEQPACKET 报文队列条数上限 `LX_SP_DG_MAX=4` 与 SCM 队列上限同值，每条成功报文各记一条 SCM 且消费时同步移出，队列满（4 条）时 `lx_sp_write_f` 先于记录返回 `-EAGAIN`/`LX_RET_RETRY`，故 `pr<0` 无到达路径（队列上限同值造成）。 |
| 29718 | DGRAM/SEQPACKET READV PEEK 成功后消费读 `return rc;`（`LX_RET_RETRY`） | PEEK 刚返回非零报文且对象非阻塞标志未变时，同任务内无其他执行流抢占，消费读必立即成功；阻塞 PEEK 已在前面返回 `LX_RET_RETRY`，故消费读不会转 RETRY。 |
| 29722 | DGRAM/SEQPACKET READV 消费读 `rc < 0` `return rc;` | 同上：PEEK 已确认队列头有报文，消费者只有本任务，单线程宿主模型下消费读无失败路径（slot 守卫已过、PEEK 与消费间无并发关闭）。 |
| 29735 | eventfd 分支 slot 守卫 `return -LX_EBADF;` | `LX_FD_EVENTFD` fd 的 `f->pipe` 由 `lx_evfd_create` 分配且对象槽在 fd 存活期间有效，fd 表不变式不可破坏。 |
| 29800 | timerfd 分支 slot 守卫 `return -LX_EBADF;` | 同上（`LX_FD_TIMERFD` / `s_tfd[]`）。 |
| 29850 | signalfd 分支 slot 守卫 `return -LX_EBADF;` | 同上（`LX_FD_SIGNALFD` / `s_sfd[]`）。 |
| 29828 | timerfd 向量读 `lx_tfd_take_f` 返回 `r < 0` `return r;` | `lx_tfd_take_f` 仅在 slot 无效时返回负值（`-EBADF`），slot 有效性已由前面同一守卫检查，`r<0` 不可达；合法返回只有 0/1。 |
| 29875 | signalfd 向量读 `lx_sfd_take_f` 返回 `r < 0` `return r;` | 同上，`lx_sfd_take_f` 负返回只来自 slot 守卫，前面已检查。 |

其余相邻未覆盖行不属本批新增：`30111`（T71 冻结的 `lx_uring_rwv_fixed` 总长 `>0x7FFFF000` `-EINVAL`，注册缓冲表 `bv[]` 单缓冲上限使该分支在宿主无法构造）；`30954`（T57 `LX_URING_OP_SHUTDOWN` 的 `f->pipe >= LX_SP_MAX` 守卫，socketpair fd 表不变式）；`29043–29146`（T82 `lx_uring_buf_probe` 的防御/档位未跑行，仍在 T82 判据 §4.3 清单内）；更早批行沿用 T79/T80/T82 清单。

### 4.4 与 WSL 差异/订正

- **阻塞模型**：WSL 6.18 对空 pipe / 空 eventfd / 满队列 DGRAM 的阻塞 io_uring 提交是 arm poll 变 PENDING、数据到达再写 CQE；本层按 T62 既有口径用 `LX_RET_RETRY` 同步内联整条重放，重放期间不写 CQE（§1.2 边界 1，不假装异步 poll arm）。
- **DGRAM 报文长度**：WSL 允许 200000 字节报文；本层沿用 `LX_PIPE_BUF=256`，WRITEV 总长超限 `-EMSGSIZE`（§1.2 边界 4）。
- **DGRAM/SEQPACKET SCM 满分支**：因 `LX_SP_DG_MAX == LX_SP_SCM_MAX == 4`，`lx_sp_scm_record` 失败在 DGRAM 向量写不可达，新增未覆盖行按结构性证据入库（§4.3）。
- **向量读散布失败**：pipe/STREAM 已取走字节不退回（同 T47/T48 AIO 口径）；DGRAM/SEQPACKET 先 PEEK 后散布，失败保留报文；eventfd 散布失败还原计数（semaphore `count++` 或还原原值）；timerfd/signalfd 先出队不还回（§1.2 边界 3/5/6）。
- **`off` 规则**：pipe/eventfd/timerfd/signalfd 忽略 `off`；socketpair `off!=0 && off!=~0` → `-ESPIPE`；`off=0`/`~0` 成功，与 WSL 6.18 探针一致。
- **`READV_FIXED`/`WRITEV_FIXED`**：T71 冻结口径不变，FILE/MEMFD 之外仍 `-EOPNOTSUPP`（含 pipe/socketpair/eventfd 对象），T71 旧断言未回归。
- **档位**：eventfd/timerfd/signalfd 对象路径仅 `ARKRTOS_USE_LINUX_SELECT=1` 档编入；socketpair 仅 `ARKRTOS_USE_LINUX_SOCKET=1` 档编入；非对应档 fd 不可创建，io_uring 分支如实 `-EOPNOTSUPP`。
