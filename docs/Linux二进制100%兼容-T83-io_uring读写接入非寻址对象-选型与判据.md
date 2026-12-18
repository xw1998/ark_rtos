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

（读数后回填）

### 4.2 门禁与覆盖率

（读数后回填）

### 4.3 新增未覆盖行清单与结构性证据

（读数后回填）

### 4.4 与 WSL 差异/订正

（读数后回填）
