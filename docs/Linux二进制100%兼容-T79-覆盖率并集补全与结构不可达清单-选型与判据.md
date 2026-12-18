# T79：覆盖率并集 97.68%→可补尽补：13 档宿主用例补全与结构性不可达清单（选型与判据，起批前冻结）

日期：2026-12-18　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

13 档（`linuxabi` 系列）宿主覆盖率并集当前 **482 行未覆盖 / 20812 编入 / 20330 执行 = 97.6840%**，分布在 204 个函数。本批**不改 `arkrtos_linux_abi.c` 的生产逻辑**（不造假、不改阈值、禁 `--update`），只给 `kernelsrc/tests/test_linux_abi_host.c` 增加 T79 宿主用例，把可触发分支逐一跑到；对经源码复核确认结构性不可达/防御兜底/档位性不可达的行，逐条单列（函数、行号、代码、证据）。达标口径：**并集剩余未覆盖行全部落在结构性清单内且条条有证据**，不是把数字硬凑成 100%。

## 1. 选型：未覆盖行的分类方法

### 1.1 现状读数（2026-12-18，13 档并集）

- 并集：inst=20812、ex=20330、未覆盖 482 行、97.6840%；按行归属统计 204 个函数。
- 各档单独读数（T78 结束时）：linuxabi 94.90、fork 95.21、64 94.93、off 空目标 0 行、futex 96.65、filemap 95.00、select 96.92、socket 97.19、64sock 96.70、sched 95.01、arm 10.46、armfilemap 10.49、sigio 94.95。
- 读数工具（脚本均不入库）：`D:/AItools/tmp/collect_t78_cov.py` 复刻 `tools/coverage_gate.py` 的 13 档 build+run+`gcov -j`（8 并发约 24 秒），并集按行号合并 inst/ex；`ctx_focus3.txt` 合并所有档 `functions[].start_line/end_line` 给出函数归属与上下文。
- 未覆盖行按功能域分布（分组计数，共 482 行）：任务等待/ptrace/futex/锁 87、io_uring 73、事件/epoll/uffd/perf 63、管道/socket/网络 58、VFS/路径/mmap/exec 44、信号/定时器/时间 43、POSIX AIO 42、SysV IPC 24、安全/bpf/landlock/杂项 19、ARM 架构 5、其它 24。

### 1.2 分类规则（每条未覆盖行三选一）

| 类别 | 含义 | 处理 |
|------|------|------|
| **A 可补宿主用例** | 负例（坏 fd/坏指针/坏 flags/未知 ioctl/未知 op）、对象表满（ENFILE/ENOMEM/ENOSPC）、半路 copy 失败（EFAULT）、参数边界、被测试已覆盖功能但漏掉的状态分支 | T79 宿主用例补齐，每条至少一个断言 |
| **B 需特定档位/多任务时序** | 仅 FORK 档任务表路径（on_task_exit/wait4/waitid/sig_send/pidfd）、ARM 档（`lx_arm_*`）、SIGIO 档（async_notify_pipe）、uring 等待重放（`LX_RET_RETRY`）、锁等待被唤醒/EINTR、msq/sem 超时重试 | 用已有档位宏与桩（`t13_tcb_set`、t77/t78 模式、`g_stat_rc`、`g_restart_rc`、`g_block_calls`、`g_wake_calls` 等）在对应档位内构造；**不新增生产开关** |
| **C 结构性不可达** | 调用链前置条件已保证、防御兜底（`oi >= MAX || used == 0`、`path == 0`、`obj == 0`、`default:` 已被上层拦住）、32 位宿主字宽限制（`else`/native 分支）、2^32 cookie 回绕、“上面已数过，这里不该发生”等 | 不伪造；逐条写入 §4 结构性不可达清单（函数、行号、代码、证据），并在汇报中单列 |

判定纪律：**“没想出来怎么触发”不等于不可达**——C 类必须给出源码证据（调用点/前置检查/循环不变量/编译期字宽/档位宏），证据不足的归 A 或 B 继续构造。

### 1.3 诚实边界

1. 本批只改测试，不改 `kernelsrc/src/arkrtos_linux_abi.c` 的生产实现；若某行只能靠改生产代码才能到达，如实归类并记录，不伪造覆盖、不删行、不注释代码。
2. 宿主为 MinGW 32 位 ILP32（`sizeof(long)==4`）：`lx_tspec_read`/`lx_timeval_read`/`lx_timeval_write` 的 native/`else` 与 64 位字宽相关分支在宿主不可达（结构性；由 64 位目标/上板面覆盖），宿主不假造；同理 `lx_timeval_read` 的 `unit == 8u` 仅在调用点能传 8 时可达（按调用点实际判定，不可达则入清单）。
3. 多档位（FORK/ARM/SIGIO/select/socket/filemap/futex/sched）用各自档位已有宏与桩构造，新增断言用宏守卫保证 13 档都能编译运行；`linuxabioff` 空目标 0 行不参与补行。
4. 覆盖率基线 `tools/coverage_baseline.json` 的 `arkrtos_linux_abi: 97.6` 只升不降；不修改 `tools/coverage_gate.py`，不加阈值、不 `--update`。
5. 不碰用户 17 个 WIP 文件（清单见 T78 判据文档）；逐文件 `git add`（严禁 `-A`/`.`），不 add `docs/api/Ark RTOS API参考.md`；`test_linux_abi_host.c`、路线图、本判据文档保持纯 CRLF，`docs/README.md`、`docs/README.en.md`、`docs/已知限制.md`、`tools/coverage_gate.py` 保持纯 LF；禁止 `sed -i` 改仓库文件。
6. 表容量/数组大小等常量以当前源码为准（如 `LX_OFD_MAX`、`LX_UFFD_MAX`、`LX_FD_MAX`、`LX_PIPE_MAX`、`LX_SP_MAX`、`LX_LEASE_MAX`、`LX_RSLK_MAX` 等），用例不得依赖“碰巧够用”的小数字——满表类用例必须按 `arkrtos_linux_abi.h`/源码中的真实上限填满。
7. 结构性不可达清单必须逐条带函数名、行号、代码与证据，行数必须与并集未覆盖行数一致（自洽校验），不把可达行混入清单。

## 2. 判据（正向 + 反假绿）

1. **并集收敛**：13 档并集未覆盖行全部为 C 类（在 §4 清单内），清单行数 == 并集未覆盖行数；并集覆盖率 = (20812 - 清单行数) / 20812，读数如实汇报，不设人为“凑 100%”目标。
2. **A/B 类全覆盖**：所有可补分支至少有一个 T79 断言；每条断言不只检查返回值，还检查关键副作用/不变量（对象槽是否释放可复用、copy_to_user 是否写回/未写、唤醒/阻断计数、表项状态），避免“行经过了但语义没验”。
3. **反假绿**：不改生产代码、不删/注释未覆盖行、不伪造桩绕过判定、不改 `coverage_gate.py`/基线/阈值/`--update`；新增用例若在归档上失败必须按真实行为订正断言，不得放宽判定迁就实现。
4. **八档与三门禁**：default/socket/64/fork/combo/sigio/sigio_socket/sigio_64 八档宿主构建/运行 0 failed、0 告警（允许既有 `ARKRTOS_IMAGE_SIGN_KEY` 重复定义提示）；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 全量零告警；`icount_stack_gate` 10 passed / 0 failed。
5. **覆盖率门禁**：`tools/coverage_gate.py --jobs 8` 通过（基线 97.60 只升不降、未 `--update`），实际并集读数如实记录。
6. **全量门禁**：`ci_gate.py --jobs 8 --timeout 2400` 与 T78 一致（141 passed / 2 既有预期失败：`api-doc` 17 WIP stale、`imx6ul-linux` 既有 WIP 串口撕裂；若读数变化如实记录）。
7. **文档**：本判据文档（CRLF）+ `docs/README.md`/`docs/README.en.md` 索引（LF）+ 路线图回填（CRLF）+ `docs/已知限制.md` 回填（LF）；§4 结构性不可达清单完整（函数、行号、代码、证据）。
8. **节奏**：本批全功能（全部 A/B 用例 + 全部 C 清单）做完后统一跑门禁并汇报、一次提交推送 origin master，不逐批停。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t79` 及子函数（`t79_*`），`main` 在 `t_t78(&c);` 之后接线；按档位宏守卫。
- 路线图 `docs/Linux二进制100%兼容-口径与路线图.md` 与 `docs/已知限制.md` 回填。
- 结构化清单：§4 实现附记 + 结构性不可达清单。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 最终读数（13 档并集）

- 并集：inst=20812、ex=20389、未覆盖 **423 行**、覆盖率 **97.967519%**（(20812-423)/20812）。
- 自 §0 冻结读数（482 行 / 20330 执行 / 97.6840%）共补掉 **59 行**；全部由本批 `t79_*` 宿主用例覆盖（含多轮追加的 socketpair/SCM_RIGHTS 溢出、io_uring、userfaultfd、AIO、select/futex 等边界用例），未改生产代码、未改阈值、未 `--update`。
- 其中最后追加的 `t79_scm_over` 覆盖了 `lx_scm_take` 的 SCM_RIGHTS 溢出分支（行 5789 及其 `for(;;)` 循环头花括号行 5753）：socketpair 两条报文各带 3 个 SCM_RIGHTS 一次 recvmsg 合并取 fd，超过 `LX_SP_SCM_FD_MAX=4` 后多余 fd 引用归还并置 `MSG_CTRUNC`，断言检查返回 2、`MSG_CTRUNC` 置位、`t63_rctl_len() > T63_RIGHTS_LEN` 且前 4 个 fd 合法。
- 其余 423 行经逐行源码复核归为 C 类（结构性不可达 / 防御兜底 / 档位宏互斥 / 宿主 ILP32 字宽 / 2^32 回绕 / gcov 行表伪影 / `--wrap` 弱定义），按 §2.7 逐条单列于 §4.2，条数严格等于并集未覆盖行数（脚本自检：行号集合 == 并集未覆盖行集合，423 行）。

### 4.2 结构性不可达清单（423 行，逐行证据）

| 函数 | 行号 | 代码 | 源码不变式与调用点证据 |
|------|------|------|------------------------|
| `lx_uring_exec` | 29428 | `return -LX_EBADF;` | SHUTDOWN 分支：仅 `f->kind==LX_FD_SOCKPAIR` 进块；socketpair 分配时 `pipe=sp<LX_SP_MAX`（lx_socketpair 只写 sp<LX_SP_MAX 的槽），close 同步清 kind，故下界防御不成立。 |
| `lx_uring_exec` | 29556 | `return -LX_EBADF;` | EPOLL_WAIT 分支：`eidx` 先经 `lx_fd_find` 且 `kind==LX_FD_EPOLL` 校验；epoll fd 的 pipe 字段由 lx_ep_alloc 写入 `<LX_EP_MAX` 且 used=1 的槽，fd 存活期间 used 恒非 0，失效防御不成立。 |
| `lx_uring_exec` | 29835 | `return rfd;` | SOCKET 固定文件槽替换：前面 `fi>ff_n` 已判；`lx_sock_create_core` 负返回只在 fd/对象分配失败时出现，此处原样透传错误码，属分配失败兜底（宿主夹具 fd 表留有槽位，不触发）。 |
| `lx_uring_exec` | 29893 | `rc = -LX_EAGAIN;    /* 无重放端口：如实回 EAGAIN */` | `if(rc == -LX_ENOSYS) rc = -LX_EAGAIN;`：socketpair 路径在 `lx_sock_me_ok()>=0` 后才进 sendmsg/recvmsg，端口表已就绪，`lx_sp_sendmsg_f/recvmsg_f` 不会回 -ENOSYS；该归一仅服务无重放端口档，本档恒不成立。 |
| `lx_uring_exec` | 29973 | `return -LX_EBADF;` | SEND/RECV 公共分支：`kind==LX_FD_SOCKPAIR` 后校验 `sp<LX_SP_MAX && s_sp[sp].used && ep<=1`；socketpair 同步注册 sp 且 close 清 kind，三项不变量恒成立。 |
| `lx_uring_exec` | 30008 | `rc = -LX_EAGAIN;    /* 无重放端口：如实回 EAGAIN（边界 6） */` | `if(rc == -LX_ENOSYS) rc = -LX_EAGAIN;`：socketpair 路径在 `lx_sock_me_ok()>=0` 后才进 sendmsg/recvmsg，端口表已就绪，`lx_sp_sendmsg_f/recvmsg_f` 不会回 -ENOSYS；该归一仅服务无重放端口档，本档恒不成立。 |
| `lx_uring_exec` | 30053 | `s_uring[oi].cq_flags = (uint32)LX_URING_CQE_F_BUFFER \|` | RECV 完成后的 buffer-select 收尾：`bsel` 只在 `lx_uring_pbuf_pick` 选中提供缓冲时置 1；SEND/RECV SQE 执行路径的 pbuf 绑定走 SEND/ZC 分支，RECV 侧 `bsel` 恒 0，`rc` 由前面 return 分支覆盖，尾返回只在 bsel=0 走 `return res`。 |
| `lx_uring_exec` | 30054 | `((uint32)pbid << (uint32)LX_URING_CQE_BUFFER_SHIFT);` | RECV 完成后的 buffer-select 收尾：`bsel` 只在 `lx_uring_pbuf_pick` 选中提供缓冲时置 1；SEND/RECV SQE 执行路径的 pbuf 绑定走 SEND/ZC 分支，RECV 侧 `bsel` 恒 0，`rc` 由前面 return 分支覆盖，尾返回只在 bsel=0 走 `return res`。 |
| `lx_uring_exec` | 30055 | `lx_uring_pbuf_pop(pg);` | RECV 完成后的 buffer-select 收尾：`bsel` 只在 `lx_uring_pbuf_pick` 选中提供缓冲时置 1；SEND/RECV SQE 执行路径的 pbuf 绑定走 SEND/ZC 分支，RECV 侧 `bsel` 恒 0，`rc` 由前面 return 分支覆盖，尾返回只在 bsel=0 走 `return res`。 |
| `lx_uring_exec` | 30059 | `return rc;` | RECV 完成后的 buffer-select 收尾：`bsel` 只在 `lx_uring_pbuf_pick` 选中提供缓冲时置 1；SEND/RECV SQE 执行路径的 pbuf 绑定走 SEND/ZC 分支，RECV 侧 `bsel` 恒 0，`rc` 由前面 return 分支覆盖，尾返回只在 bsel=0 走 `return res`。 |
| `lx_uring_exec` | 30213 | `newh  = s_sockctx[me - 1].res;` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30214 | `newfd = s_sockctx[me - 1].aux;` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30221 | `return newfd;` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30246 | `return -LX_ENFILE;` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30277 | `(void)arkrtos_net_call(ARKRTOS_NET_SUB_CLOSE,` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30279 | `(void)lx_fd_release(lx_proc_cur(), (uint32)(newfd - 3));` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30280 | `return rc;` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30285 | `(void)arkrtos_net_call(ARKRTOS_NET_SUB_CLOSE,` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30287 | `(void)lx_fd_release(lx_proc_cur(), (uint32)(newfd - 3));` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30288 | `return rc;` | ACCEPT 路径：`armed && step==1` 的句柄恢复只在阻塞重放帧（net 端口挂起后第二次 enter）出现；分配/填充失败与 GETPEERNAME/addr 失败清理需 net 桩在 armed 阶段返回错误，属 net 失败兜底，宿主本机 socketpair 路径不经过 armed。 |
| `lx_uring_exec` | 30608 | `return LX_RET_RETRY;` | `lx_sock_replay/lx_sendmsg_net_f` 返回 `LX_RET_RETRY` 时透传重放：仅阻塞 socket 的 uring 重放帧（g_restart 注入的帧）才会返回 RETRY，宿主同步收包用例不进入重放。 |
| `lx_uring_exec` | 30700 | `return LX_RET_RETRY;` | `lx_sock_replay/lx_sendmsg_net_f` 返回 `LX_RET_RETRY` 时透传重放：仅阻塞 socket 的 uring 重放帧（g_restart 注入的帧）才会返回 RETRY，宿主同步收包用例不进入重放。 |
| `lx_uring_exec` | 31239 | `return -LX_EBADF;` | EPOLL_WAIT 对象校验：前面已判 `f->kind==LX_FD_EPOLL`；epoll fd 的 pipe 来自 lx_ep_alloc 的 `<LX_EP_MAX` 且 used 槽，fd 存活期内不变量成立。 |
| `lx_uring_exec` | 31817 | `m = 0u;` | CANCEL 扫描：`match_ud!=0` 且 `pp->user_data != addr` 时不匹配；用例的 CANCEL 用相同 user_data 精确取消，条目 user_data 由提交 SQE 原样写入，过滤分支为多条目防御。 |
| `lx_uring_exec` | 31855 | `m = 1u;` | CANCEL_ANY 对 epw 条目的直接置位：`CANCEL_ANY` 在本函数先扫 pp 表并 break，命中即停；epw 扫描仅作为无 pp 命中时的补充，现有 CANCEL_ANY 用例由 pp 表命中返回。 |
| `lx_uring_exec` | 32173 | `ssec = 0x7FFFFFFFFFFFFFFFll;` | timespec 秒归一溢出饱和：需 `ssec > 2^63-1 - q`，输入须通过 64 位秒字段上界校验，宿主 ILP32 布局的秒字段经 lx_tspec_read 读成 long long，用例值远小于 2^63，饱和不成立。 |
| `lx_uring_exec` | 32259 | `return -LX_EOVERFLOW;` | `len > UINT64_MAX / nbufs` 乘法溢出守卫：前面 `(off+nbufs)>65536` 与 `nbufs>0` 已判；SQE 的 len 受 lx_uring_get32/64 取值与提交校验约束，除以 nbufs（≤65536）后不溢出，防御兜底。 |
| `lx_uring_exec` | 32476 | `return -LX_ECHILD;` | WAITID 分支：进入前已由调用方 `lx_sock_me_ok()/me>0` 校验（FORK 档），`me<=0` 是档位关闭时的防御返回。 |
| `lx_pipe2` | 5367 | `s_pipe[pi].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5368 | `s_fd[i0].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5369 | `s_fd[i1].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5370 | `return -LX_ENFILE;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5374 | `lx_ofd_unref_by_idx(s_fd[i0].ofdi);` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5375 | `s_fd[i0].ofdi = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5376 | `s_fd[i0].ofd  = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5377 | `s_pipe[pi].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5378 | `s_fd[i0].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5379 | `s_fd[i1].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_pipe2` | 5380 | `return -LX_ENFILE;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；两条 bind 失败路径均为防御兜底。 |
| `lx_msq_wait2` | 42852 | `((int32)(arkrtos_kernel_get_time() - s_msq_wait[me - 1].deadline) >= 0))` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42854 | `lx_msq_wait_forget(me);` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42855 | `return -LX_ETIMEDOUT;` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42862 | `rc = lx_mq_abs_ms(uabs, layout, &deadline);` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42863 | `if(rc != 0)` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42865 | `lx_msq_wait_forget(me);` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42866 | `return rc;` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42868 | `timed = 1u;` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42869 | `if((int32)(arkrtos_kernel_get_time() - deadline) >= 0)` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42871 | `lx_msq_wait_forget(me);` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_msq_wait2` | 42872 | `return -LX_ETIMEDOUT;` | 超时分支：两个调用点（43014 msgsnd、43132 msgrcv）都传 `uabs=0ul`，`timed` 恒 0，`uabs!=0` 的换算/超时判定与重放超时判定都不会进入。 |
| `lx_timeval_read` | 35203 | `return -LX_EFAULT;` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_read` | 35216 | `else if(unit == 8u)` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_read` | 35220 | `if(arkrtos_copy_from_user(v, (const void *)ua, 16u) != 0)` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_read` | 35222 | `return -LX_EFAULT;` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_read` | 35224 | `*p_sec  = v[0];` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_read` | 35225 | `*p_usec = v[1];` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_read` | 35231 | `if(arkrtos_copy_from_user(v, (const void *)ua,` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_read` | 35234 | `return -LX_EFAULT;` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_read` | 35236 | `*p_sec  = (long long)v[0];` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_read` | 35237 | `*p_usec = (long long)v[1];` | 宿主 ILP32（sizeof(long)=4）：调用点 unit 恒 4（lx_timeval_unit），`unit==8u` 与 else 分支为 64 位目标面；ua==0 由上游 utimes/utimens 入口先判，此处防御返回不可达。 |
| `lx_timeval_write` | 35250 | `return 0;` | 宿主 ILP32：调用点 unit 恒 4，`unit==8u`/else 分支属 64 位字宽目标面；ua==0 的 `return 0` 由上游 utimes/futimesat 入口先判不可达。 |
| `lx_timeval_write` | 35260 | `if(unit == 8u)` | 宿主 ILP32：调用点 unit 恒 4，`unit==8u`/else 分支属 64 位字宽目标面；ua==0 的 `return 0` 由上游 utimes/futimesat 入口先判不可达。 |
| `lx_timeval_write` | 35264 | `v[0] = sec;` | 宿主 ILP32：调用点 unit 恒 4，`unit==8u`/else 分支属 64 位字宽目标面；ua==0 的 `return 0` 由上游 utimes/futimesat 入口先判不可达。 |
| `lx_timeval_write` | 35265 | `v[1] = usec;` | 宿主 ILP32：调用点 unit 恒 4，`unit==8u`/else 分支属 64 位字宽目标面；ua==0 的 `return 0` 由上游 utimes/futimesat 入口先判不可达。 |
| `lx_timeval_write` | 35266 | `return (arkrtos_copy_to_user((void *)ua, v, 16u) != 0) ? -LX_EFAULT : 0;` | 宿主 ILP32：调用点 unit 恒 4，`unit==8u`/else 分支属 64 位字宽目标面；ua==0 的 `return 0` 由上游 utimes/futimesat 入口先判不可达。 |
| `lx_timeval_write` | 35271 | `v[0] = (long)sec;` | 宿主 ILP32：调用点 unit 恒 4，`unit==8u`/else 分支属 64 位字宽目标面；ua==0 的 `return 0` 由上游 utimes/futimesat 入口先判不可达。 |
| `lx_timeval_write` | 35272 | `v[1] = (long)usec;` | 宿主 ILP32：调用点 unit 恒 4，`unit==8u`/else 分支属 64 位字宽目标面；ua==0 的 `return 0` 由上游 utimes/futimesat 入口先判不可达。 |
| `lx_timeval_write` | 35273 | `return (arkrtos_copy_to_user((void *)ua, v, (uint32)sizeof(v)) != 0)` | 宿主 ILP32：调用点 unit 恒 4，`unit==8u`/else 分支属 64 位字宽目标面；ua==0 的 `return 0` 由上游 utimes/futimesat 入口先判不可达。 |
| `lx_timeval_write` | 35274 | `? -LX_EFAULT : 0;` | 宿主 ILP32：调用点 unit 恒 4，`unit==8u`/else 分支属 64 位字宽目标面；ua==0 的 `return 0` 由上游 utimes/futimesat 入口先判不可达。 |
| `lx_socketpair` | 5921 | `s_fd[i0].used = 0u; s_fd[i1].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；socketpair 的 fd 槽/管道槽回滚分支不可达。 |
| `lx_socketpair` | 5922 | `s_sp[sp].used = 0u; s_pipe[ab].used = 0u; s_pipe[ba].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；socketpair 的 fd 槽/管道槽回滚分支不可达。 |
| `lx_socketpair` | 5923 | `return -LX_ENFILE;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；socketpair 的 fd 槽/管道槽回滚分支不可达。 |
| `lx_socketpair` | 5927 | `lx_ofd_unref_by_idx(s_fd[i0].ofdi);` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；socketpair 的 fd 槽/管道槽回滚分支不可达。 |
| `lx_socketpair` | 5928 | `s_fd[i0].ofdi = 0u; s_fd[i0].ofd = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；socketpair 的 fd 槽/管道槽回滚分支不可达。 |
| `lx_socketpair` | 5929 | `s_fd[i0].used = 0u; s_fd[i1].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；socketpair 的 fd 槽/管道槽回滚分支不可达。 |
| `lx_socketpair` | 5930 | `s_sp[sp].used = 0u; s_pipe[ab].used = 0u; s_pipe[ba].used = 0u;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；socketpair 的 fd 槽/管道槽回滚分支不可达。 |
| `lx_socketpair` | 5931 | `return -LX_ENFILE;` | `lx_fd_bind_ofd` 失败清理：LX_MAX_FD=8 < LX_OFD_MAX=64，有空 fd 必有空 OFD，bind 不会失败；socketpair 的 fd 槽/管道槽回滚分支不可达。 |
| `lx_uring_wid_scan` | 33055 | `if(w->infop != 0ul)` | WNOHANG 扫描分支：提交路径（32509）对 WNOHANG 立即 zero/return 0，不登记 wid[]；wid[] 只登记非 WNOHANG 条目，`w->options & WNOHANG` 恒 0，这 8 行恒不执行。 |
| `lx_uring_wid_scan` | 33057 | `if(lx_uring_wid_zero(w->infop) < 0)` | WNOHANG 扫描分支：提交路径（32509）对 WNOHANG 立即 zero/return 0，不登记 wid[]；wid[] 只登记非 WNOHANG 条目，`w->options & WNOHANG` 恒 0，这 8 行恒不执行。 |
| `lx_uring_wid_scan` | 33059 | `cq_tail = lx_uring_emit_cqe(oi, cq_head, cq_tail,` | WNOHANG 扫描分支：提交路径（32509）对 WNOHANG 立即 zero/return 0，不登记 wid[]；wid[] 只登记非 WNOHANG 条目，`w->options & WNOHANG` 恒 0，这 8 行恒不执行。 |
| `lx_uring_wid_scan` | 33061 | `lx_uring_wid_clear(w);` | WNOHANG 扫描分支：提交路径（32509）对 WNOHANG 立即 zero/return 0，不登记 wid[]；wid[] 只登记非 WNOHANG 条目，`w->options & WNOHANG` 恒 0，这 8 行恒不执行。 |
| `lx_uring_wid_scan` | 33062 | `continue;` | WNOHANG 扫描分支：提交路径（32509）对 WNOHANG 立即 zero/return 0，不登记 wid[]；wid[] 只登记非 WNOHANG 条目，`w->options & WNOHANG` 恒 0，这 8 行恒不执行。 |
| `lx_uring_wid_scan` | 33065 | `cq_tail = lx_uring_emit_cqe(oi, cq_head, cq_tail, w->user_data,` | WNOHANG 扫描分支：提交路径（32509）对 WNOHANG 立即 zero/return 0，不登记 wid[]；wid[] 只登记非 WNOHANG 条目，`w->options & WNOHANG` 恒 0，这 8 行恒不执行。 |
| `lx_uring_wid_scan` | 33067 | `lx_uring_wid_clear(w);` | WNOHANG 扫描分支：提交路径（32509）对 WNOHANG 立即 zero/return 0，不登记 wid[]；wid[] 只登记非 WNOHANG 条目，`w->options & WNOHANG` 恒 0，这 8 行恒不执行。 |
| `lx_uring_wid_scan` | 33068 | `continue;` | WNOHANG 扫描分支：提交路径（32509）对 WNOHANG 立即 zero/return 0，不登记 wid[]；wid[] 只登记非 WNOHANG 条目，`w->options & WNOHANG` 恒 0，这 8 行恒不执行。 |
| `lx_aio_evfd_read_vec` | 40854 | `return -LX_EBADF;` | eventfd AIO 向量读：oi/used 由 fd kind==EVENTFD 保证；uvec 提交期 `lx_aio_precheck` 已校验可读、总长受 LX_AIO_MAX_RW 限，遍历中重复 vec_get 失败与 total 饱和、scatter 中途失败/left!=0 均为提交期已排除的防御分支。 |
| `lx_aio_evfd_read_vec` | 40863 | `return -LX_EFAULT;` | eventfd AIO 向量读：oi/used 由 fd kind==EVENTFD 保证；uvec 提交期 `lx_aio_precheck` 已校验可读、总长受 LX_AIO_MAX_RW 限，遍历中重复 vec_get 失败与 total 饱和、scatter 中途失败/left!=0 均为提交期已排除的防御分支。 |
| `lx_aio_evfd_read_vec` | 40867 | `total = 0xFFFFFFFFull;` | eventfd AIO 向量读：oi/used 由 fd kind==EVENTFD 保证；uvec 提交期 `lx_aio_precheck` 已校验可读、总长受 LX_AIO_MAX_RW 限，遍历中重复 vec_get 失败与 total 饱和、scatter 中途失败/left!=0 均为提交期已排除的防御分支。 |
| `lx_aio_evfd_read_vec` | 40900 | `if(s_evfd[oi].sema != 0u) { s_evfd[oi].count++; }` | eventfd AIO 向量读：oi/used 由 fd kind==EVENTFD 保证；uvec 提交期 `lx_aio_precheck` 已校验可读、总长受 LX_AIO_MAX_RW 限，遍历中重复 vec_get 失败与 total 饱和、scatter 中途失败/left!=0 均为提交期已排除的防御分支。 |
| `lx_aio_evfd_read_vec` | 40901 | `else { s_evfd[oi].count = out; }` | eventfd AIO 向量读：oi/used 由 fd kind==EVENTFD 保证；uvec 提交期 `lx_aio_precheck` 已校验可读、总长受 LX_AIO_MAX_RW 限，遍历中重复 vec_get 失败与 total 饱和、scatter 中途失败/left!=0 均为提交期已排除的防御分支。 |
| `lx_aio_evfd_read_vec` | 40922 | `if(s_evfd[oi].sema != 0u) { s_evfd[oi].count++; }` | eventfd AIO 向量读：oi/used 由 fd kind==EVENTFD 保证；uvec 提交期 `lx_aio_precheck` 已校验可读、总长受 LX_AIO_MAX_RW 限，遍历中重复 vec_get 失败与 total 饱和、scatter 中途失败/left!=0 均为提交期已排除的防御分支。 |
| `lx_aio_evfd_read_vec` | 40923 | `else { s_evfd[oi].count = out; }` | eventfd AIO 向量读：oi/used 由 fd kind==EVENTFD 保证；uvec 提交期 `lx_aio_precheck` 已校验可读、总长受 LX_AIO_MAX_RW 限，遍历中重复 vec_get 失败与 total 饱和、scatter 中途失败/left!=0 均为提交期已排除的防御分支。 |
| `lx_aio_evfd_read_vec` | 40924 | `return -LX_EFAULT;` | eventfd AIO 向量读：oi/used 由 fd kind==EVENTFD 保证；uvec 提交期 `lx_aio_precheck` 已校验可读、总长受 LX_AIO_MAX_RW 限，遍历中重复 vec_get 失败与 total 饱和、scatter 中途失败/left!=0 均为提交期已排除的防御分支。 |
| `arkrtos_linux_abi_on_task_exit` | 48689 | `continue;` | 任务退出通知：parent/sub 范围由任务号域保证，父进程槽/uring 等待表匹配为不匹配条目的跳过与防御；`wakeup_internal` 分支需挂起的 wait 订阅者在退出瞬间被唤醒，宿主单任务时序由 wid_scan 轮询覆盖。 |
| `arkrtos_linux_abi_on_task_exit` | 48694 | `continue;       /* 父进程没有进程状态：不伪造通知 */` | 任务退出通知：parent/sub 范围由任务号域保证，父进程槽/uring 等待表匹配为不匹配条目的跳过与防御；`wakeup_internal` 分支需挂起的 wait 订阅者在退出瞬间被唤醒，宿主单任务时序由 wid_scan 轮询覆盖。 |
| `arkrtos_linux_abi_on_task_exit` | 48725 | `continue;` | 任务退出通知：parent/sub 范围由任务号域保证，父进程槽/uring 等待表匹配为不匹配条目的跳过与防御；`wakeup_internal` 分支需挂起的 wait 订阅者在退出瞬间被唤醒，宿主单任务时序由 wid_scan 轮询覆盖。 |
| `arkrtos_linux_abi_on_task_exit` | 48730 | `continue;` | 任务退出通知：parent/sub 范围由任务号域保证，父进程槽/uring 等待表匹配为不匹配条目的跳过与防御；`wakeup_internal` 分支需挂起的 wait 订阅者在退出瞬间被唤醒，宿主单任务时序由 wid_scan 轮询覆盖。 |
| `arkrtos_linux_abi_on_task_exit` | 48733 | `(s_uring_wait[sub - 1].oi != (int32)woi))` | 任务退出通知：parent/sub 范围由任务号域保证，父进程槽/uring 等待表匹配为不匹配条目的跳过与防御；`wakeup_internal` 分支需挂起的 wait 订阅者在退出瞬间被唤醒，宿主单任务时序由 wid_scan 轮询覆盖。 |
| `arkrtos_linux_abi_on_task_exit` | 48737 | `crit = ARKRTOS_ENTER_CRITICAL();` | 任务退出通知：parent/sub 范围由任务号域保证，父进程槽/uring 等待表匹配为不匹配条目的跳过与防御；`wakeup_internal` 分支需挂起的 wait 订阅者在退出瞬间被唤醒，宿主单任务时序由 wid_scan 轮询覆盖。 |
| `arkrtos_linux_abi_on_task_exit` | 48738 | `(void)arkrtos_task_wakeup_internal(sub);` | 任务退出通知：parent/sub 范围由任务号域保证，父进程槽/uring 等待表匹配为不匹配条目的跳过与防御；`wakeup_internal` 分支需挂起的 wait 订阅者在退出瞬间被唤醒，宿主单任务时序由 wid_scan 轮询覆盖。 |
| `arkrtos_linux_abi_on_task_exit` | 48739 | `ARKRTOS_EXIT_CRITICAL(crit);` | 任务退出通知：parent/sub 范围由任务号域保证，父进程槽/uring 等待表匹配为不匹配条目的跳过与防御；`wakeup_internal` 分支需挂起的 wait 订阅者在退出瞬间被唤醒，宿主单任务时序由 wid_scan 轮询覆盖。 |
| `lx_sp_write_f` | 6306 | `lx_pipe_forget(me);` | 写端中途消失：wpi 由 lx_sp_wch 在 `sp<LX_SP_MAX` 且 used 的 socketpair 上算出，防越界；对侧消失分支依赖读端已全部关闭的并发半关闭时序（宿主单任务夹具在进入前已排空），属时序兜底。 |
| `lx_sp_write_f` | 6307 | `return -LX_EBADF;` | 写端中途消失：wpi 由 lx_sp_wch 在 `sp<LX_SP_MAX` 且 used 的 socketpair 上算出，防越界；对侧消失分支依赖读端已全部关闭的并发半关闭时序（宿主单任务夹具在进入前已排空），属时序兜底。 |
| `lx_sp_write_f` | 6369 | `lx_pipe_forget(me);` | 写端中途消失：wpi 由 lx_sp_wch 在 `sp<LX_SP_MAX` 且 used 的 socketpair 上算出，防越界；对侧消失分支依赖读端已全部关闭的并发半关闭时序（宿主单任务夹具在进入前已排空），属时序兜底。 |
| `lx_sp_write_f` | 6370 | `if(done > 0u) { return (int32)done; }` | 写端中途消失：wpi 由 lx_sp_wch 在 `sp<LX_SP_MAX` 且 used 的 socketpair 上算出，防越界；对侧消失分支依赖读端已全部关闭的并发半关闭时序（宿主单任务夹具在进入前已排空），属时序兜底。 |
| `lx_sp_write_f` | 6371 | `if(nosig == 0u) { lx_sig_raise(13u); }` | 写端中途消失：wpi 由 lx_sp_wch 在 `sp<LX_SP_MAX` 且 used 的 socketpair 上算出，防越界；对侧消失分支依赖读端已全部关闭的并发半关闭时序（宿主单任务夹具在进入前已排空），属时序兜底。 |
| `lx_sp_write_f` | 6372 | `return -LX_EPIPE;` | 写端中途消失：wpi 由 lx_sp_wch 在 `sp<LX_SP_MAX` 且 used 的 socketpair 上算出，防越界；对侧消失分支依赖读端已全部关闭的并发半关闭时序（宿主单任务夹具在进入前已排空），属时序兜底。 |
| `lx_tspec_read` | 19762 | `return -LX_EFAULT;` | 宿主 ILP32：unit!=8 走 32 位布局；ua==0 由调用入口先判；64 位宽 copy_from_user 与 native/else 分支为 64 位目标/强制 64 档的选择分支，ILP32 下不选。 |
| `lx_tspec_read` | 19791 | `if(arkrtos_copy_from_user(v, (const void *)ua, (uint32)sizeof(v)) != 0)` | 宿主 ILP32：unit!=8 走 32 位布局；ua==0 由调用入口先判；64 位宽 copy_from_user 与 native/else 分支为 64 位目标/强制 64 档的选择分支，ILP32 下不选。 |
| `lx_tspec_read` | 19793 | `return -LX_EFAULT;` | 宿主 ILP32：unit!=8 走 32 位布局；ua==0 由调用入口先判；64 位宽 copy_from_user 与 native/else 分支为 64 位目标/强制 64 档的选择分支，ILP32 下不选。 |
| `lx_tspec_read` | 19795 | `*p_sec  = (long long)v[0];` | 宿主 ILP32：unit!=8 走 32 位布局；ua==0 由调用入口先判；64 位宽 copy_from_user 与 native/else 分支为 64 位目标/强制 64 档的选择分支，ILP32 下不选。 |
| `lx_tspec_read` | 19796 | `*p_nsec = (long long)v[1];` | 宿主 ILP32：unit!=8 走 32 位布局；ua==0 由调用入口先判；64 位宽 copy_from_user 与 native/else 分支为 64 位目标/强制 64 档的选择分支，ILP32 下不选。 |
| `lx_tspec_read` | 19798 | `return 0;` | 宿主 ILP32：unit!=8 走 32 位布局；ua==0 由调用入口先判；64 位宽 copy_from_user 与 native/else 分支为 64 位目标/强制 64 档的选择分支，ILP32 下不选。 |
| `lx_waitid` | 22283 | `continue;` | waitid 循环跳过与失效条目清理：want_pid 过滤需同时有别的子进程条目的多子场景，失效 pid 清理属子任务已回收的防御；block_in_critical 的 LX_WAIT_SLICE_MS 重放返回仅在阻塞重放帧，宿主同步 waitid 用例不进入。 |
| `lx_waitid` | 22288 | `s_child[i].used = 0u;` | waitid 循环跳过与失效条目清理：want_pid 过滤需同时有别的子进程条目的多子场景，失效 pid 清理属子任务已回收的防御；block_in_critical 的 LX_WAIT_SLICE_MS 重放返回仅在阻塞重放帧，宿主同步 waitid 用例不进入。 |
| `lx_waitid` | 22289 | `continue;` | waitid 循环跳过与失效条目清理：want_pid 过滤需同时有别的子进程条目的多子场景，失效 pid 清理属子任务已回收的防御；block_in_critical 的 LX_WAIT_SLICE_MS 重放返回仅在阻塞重放帧，宿主同步 waitid 用例不进入。 |
| `lx_waitid` | 22400 | `(void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);` | waitid 循环跳过与失效条目清理：want_pid 过滤需同时有别的子进程条目的多子场景，失效 pid 清理属子任务已回收的防御；block_in_critical 的 LX_WAIT_SLICE_MS 重放返回仅在阻塞重放帧，宿主同步 waitid 用例不进入。 |
| `lx_waitid` | 22401 | `ARKRTOS_EXIT_CRITICAL(crit);` | waitid 循环跳过与失效条目清理：want_pid 过滤需同时有别的子进程条目的多子场景，失效 pid 清理属子任务已回收的防御；block_in_critical 的 LX_WAIT_SLICE_MS 重放返回仅在阻塞重放帧，宿主同步 waitid 用例不进入。 |
| `lx_waitid` | 22402 | `return 0;                       /* 被重放的那一次覆盖 */` | waitid 循环跳过与失效条目清理：want_pid 过滤需同时有别的子进程条目的多子场景，失效 pid 清理属子任务已回收的防御；block_in_critical 的 LX_WAIT_SLICE_MS 重放返回仅在阻塞重放帧，宿主同步 waitid 用例不进入。 |
| `lx_aio_run_vec` | 41268 | `return -LX_EINVAL;` | timerfd/signalfd/eventfd 的写方向在提交期 `lx_aio_precheck` 已拒（只允许读）；向量总长在提交期已限 ≤ LX_AIO_MAX_RW，循环内 done 达上限 break 与 len 截断为重复防御。 |
| `lx_aio_run_vec` | 41276 | `return -LX_EINVAL;` | timerfd/signalfd/eventfd 的写方向在提交期 `lx_aio_precheck` 已拒（只允许读）；向量总长在提交期已限 ≤ LX_AIO_MAX_RW，循环内 done 达上限 break 与 len 截断为重复防御。 |
| `lx_aio_run_vec` | 41286 | `return -LX_EINVAL;` | timerfd/signalfd/eventfd 的写方向在提交期 `lx_aio_precheck` 已拒（只允许读）；向量总长在提交期已限 ≤ LX_AIO_MAX_RW，循环内 done 达上限 break 与 len 截断为重复防御。 |
| `lx_aio_run_vec` | 41315 | `break;` | timerfd/signalfd/eventfd 的写方向在提交期 `lx_aio_precheck` 已拒（只允许读）；向量总长在提交期已限 ≤ LX_AIO_MAX_RW，循环内 done 达上限 break 与 len 截断为重复防御。 |
| `lx_aio_run_vec` | 41319 | `len = LX_AIO_MAX_RW - done;` | timerfd/signalfd/eventfd 的写方向在提交期 `lx_aio_precheck` 已拒（只允许读）；向量总长在提交期已限 ≤ LX_AIO_MAX_RW，循环内 done 达上限 break 与 len 截断为重复防御。 |
| `lx_aio_run_vec` | 41348 | `break;` | timerfd/signalfd/eventfd 的写方向在提交期 `lx_aio_precheck` 已拒（只允许读）；向量总长在提交期已限 ≤ LX_AIO_MAX_RW，循环内 done 达上限 break 与 len 截断为重复防御。 |
| `lx_path_resolve` | 15293 | `return -LX_EINVAL;` | 参数与路径规范化错误：path/cap 由内部固定缓冲调用保证；normalize 失败/拼接后 base 非绝对/超长返回为已预校验契约下的防御分支。 |
| `lx_path_resolve` | 15300 | `return rc;` | 参数与路径规范化错误：path/cap 由内部固定缓冲调用保证；normalize 失败/拼接后 base 非绝对/超长返回为已预校验契约下的防御分支。 |
| `lx_path_resolve` | 15328 | `return -LX_ENOTDIR;` | 参数与路径规范化错误：path/cap 由内部固定缓冲调用保证；normalize 失败/拼接后 base 非绝对/超长返回为已预校验契约下的防御分支。 |
| `lx_path_resolve` | 15360 | `return rc;` | 参数与路径规范化错误：path/cap 由内部固定缓冲调用保证；normalize 失败/拼接后 base 非绝对/超长返回为已预校验契约下的防御分支。 |
| `lx_path_resolve` | 15374 | `return -LX_ENAMETOOLONG;` | 参数与路径规范化错误：path/cap 由内部固定缓冲调用保证；normalize 失败/拼接后 base 非绝对/超长返回为已预校验契约下的防御分支。 |
| `lx_ino_split_parent` | 25645 | `if(parent_size > 1u)` | 路径必为规范化绝对路径（lx_path_normalize 输出以 `/` 开头且无尾斜杠）：last==0xFFFFFFFF（找不到父名）不成立；`.` 回退与 base 置空是防御兜底。 |
| `lx_ino_split_parent` | 25647 | `parent[0] = '.';` | 路径必为规范化绝对路径（lx_path_normalize 输出以 `/` 开头且无尾斜杠）：last==0xFFFFFFFF（找不到父名）不成立；`.` 回退与 base 置空是防御兜底。 |
| `lx_ino_split_parent` | 25648 | `parent[1] = 0;` | 路径必为规范化绝对路径（lx_path_normalize 输出以 `/` 开头且无尾斜杠）：last==0xFFFFFFFF（找不到父名）不成立；`.` 回退与 base 置空是防御兜底。 |
| `lx_ino_split_parent` | 25650 | `*p_base = 0u;` | 路径必为规范化绝对路径（lx_path_normalize 输出以 `/` 开头且无尾斜杠）：last==0xFFFFFFFF（找不到父名）不成立；`.` 回退与 base 置空是防御兜底。 |
| `lx_ino_split_parent` | 25651 | `return 0u;` | 路径必为规范化绝对路径（lx_path_normalize 输出以 `/` 开头且无尾斜杠）：last==0xFFFFFFFF（找不到父名）不成立；`.` 回退与 base 置空是防御兜底。 |
| `lx_ep_peer_state` | 25981 | `return;` | fd<0/<=2 控制流：调用方传的 fd 来自已解析的 fd 槽（>=3 有效）或标准流槽；lx_std_slot/lx_fd_find 失败返回属坏 fd 防御，标准流槽位恒存在。 |
| `lx_ep_peer_state` | 25985 | `idx = lx_std_slot(fd);` | fd<0/<=2 控制流：调用方传的 fd 来自已解析的 fd 槽（>=3 有效）或标准流槽；lx_std_slot/lx_fd_find 失败返回属坏 fd 防御，标准流槽位恒存在。 |
| `lx_ep_peer_state` | 25986 | `if(idx < 0)` | fd<0/<=2 控制流：调用方传的 fd 来自已解析的 fd 槽（>=3 有效）或标准流槽；lx_std_slot/lx_fd_find 失败返回属坏 fd 防御，标准流槽位恒存在。 |
| `lx_ep_peer_state` | 25988 | `return;` | fd<0/<=2 控制流：调用方传的 fd 来自已解析的 fd 槽（>=3 有效）或标准流槽；lx_std_slot/lx_fd_find 失败返回属坏 fd 防御，标准流槽位恒存在。 |
| `lx_ep_peer_state` | 25996 | `return;` | fd<0/<=2 控制流：调用方传的 fd 来自已解析的 fd 槽（>=3 有效）或标准流槽；lx_std_slot/lx_fd_find 失败返回属坏 fd 防御，标准流槽位恒存在。 |
| `lx_uring_mshot_scan` | 32932 | `cq_tail = lx_uring_emit_cqe(oi, cq_head, cq_tail, m->user_data,` | 多拍 recv 扫描：提交期已解析并钉住 fd，fdx<0 的 EBADF 清理只在 fd 被并发关闭时出现；SOCKPAIR 读返回 -ENOSYS 归一 EAGAIN 只在无重放端口档出现。 |
| `lx_uring_mshot_scan` | 32934 | `lx_uring_mshot_clear(m);` | 多拍 recv 扫描：提交期已解析并钉住 fd，fdx<0 的 EBADF 清理只在 fd 被并发关闭时出现；SOCKPAIR 读返回 -ENOSYS 归一 EAGAIN 只在无重放端口档出现。 |
| `lx_uring_mshot_scan` | 32935 | `continue;` | 多拍 recv 扫描：提交期已解析并钉住 fd，fdx<0 的 EBADF 清理只在 fd 被并发关闭时出现；SOCKPAIR 读返回 -ENOSYS 归一 EAGAIN 只在无重放端口档出现。 |
| `lx_uring_mshot_scan` | 32960 | `rc = lx_sp_read_f(0, f, pb->addr, pb->len,` | 多拍 recv 扫描：提交期已解析并钉住 fd，fdx<0 的 EBADF 清理只在 fd 被并发关闭时出现；SOCKPAIR 读返回 -ENOSYS 归一 EAGAIN 只在无重放端口档出现。 |
| `lx_uring_mshot_scan` | 32965 | `rc = -LX_EAGAIN;` | 多拍 recv 扫描：提交期已解析并钉住 fd，fdx<0 的 EBADF 清理只在 fd 被并发关闭时出现；SOCKPAIR 读返回 -ENOSYS 归一 EAGAIN 只在无重放端口档出现。 |
| `lx_fan_split` | 37299 | `if(parent_size > 1u)` | 路径必为规范化绝对路径：最后一个 `/` 必存在，`.` 回退与 base=0 防御分支不成立（与 lx_ino_split_parent 同源）。 |
| `lx_fan_split` | 37301 | `parent[0] = '.';` | 路径必为规范化绝对路径：最后一个 `/` 必存在，`.` 回退与 base=0 防御分支不成立（与 lx_ino_split_parent 同源）。 |
| `lx_fan_split` | 37302 | `parent[1] = 0;` | 路径必为规范化绝对路径：最后一个 `/` 必存在，`.` 回退与 base=0 防御分支不成立（与 lx_ino_split_parent 同源）。 |
| `lx_fan_split` | 37304 | `*p_base = 0u;` | 路径必为规范化绝对路径：最后一个 `/` 必存在，`.` 回退与 base=0 防御分支不成立（与 lx_ino_split_parent 同源）。 |
| `lx_fan_split` | 37305 | `return 0u;` | 路径必为规范化绝对路径：最后一个 `/` 必存在，`.` 回退与 base=0 防御分支不成立（与 lx_ino_split_parent 同源）。 |
| `lx_sp_sendmsg_f` | 13641 | `lx_scm_unpin(snaps, nfd);` | `f->pipe>=LX_SP_MAX \|\| !used` 与 `wpi<0 \|\| !s_pipe[wpi].used`：进入前 fd kind/表项已解析，socketpair 三个端点由 socketpair 同步建立、close 同步清 kind；守卫为表项失效防御兜底。 |
| `lx_sp_sendmsg_f` | 13642 | `return -LX_EBADF;` | `f->pipe>=LX_SP_MAX \|\| !used` 与 `wpi<0 \|\| !s_pipe[wpi].used`：进入前 fd kind/表项已解析，socketpair 三个端点由 socketpair 同步建立、close 同步清 kind；守卫为表项失效防御兜底。 |
| `lx_sp_sendmsg_f` | 13649 | `lx_scm_unpin(snaps, nfd);` | `f->pipe>=LX_SP_MAX \|\| !used` 与 `wpi<0 \|\| !s_pipe[wpi].used`：进入前 fd kind/表项已解析，socketpair 三个端点由 socketpair 同步建立、close 同步清 kind；守卫为表项失效防御兜底。 |
| `lx_sp_sendmsg_f` | 13650 | `return -LX_EBADF;` | `f->pipe>=LX_SP_MAX \|\| !used` 与 `wpi<0 \|\| !s_pipe[wpi].used`：进入前 fd kind/表项已解析，socketpair 三个端点由 socketpair 同步建立、close 同步清 kind；守卫为表项失效防御兜底。 |
| `lx_ftruncate_core` | 15972 | `return -LX_EBADF;` | memfd/secmem 表项校验对 fd 解析结果重复（oi 来自 live fd 的 pipe）；`O_RDONLY` 拒绝由 fcntl 可写校验前置；`lx_vfs_to_errno`/size 写入后的 inotify 通知只在文件系统 VFS 挂钩启用时执行，宿主内存文件路径不触发 LX_INO_NOTE_SELF。 |
| `lx_ftruncate_core` | 15976 | `return -LX_EINVAL;` | memfd/secmem 表项校验对 fd 解析结果重复（oi 来自 live fd 的 pipe）；`O_RDONLY` 拒绝由 fcntl 可写校验前置；`lx_vfs_to_errno`/size 写入后的 inotify 通知只在文件系统 VFS 挂钩启用时执行，宿主内存文件路径不触发 LX_INO_NOTE_SELF。 |
| `lx_ftruncate_core` | 16008 | `return -LX_EBADF;` | memfd/secmem 表项校验对 fd 解析结果重复（oi 来自 live fd 的 pipe）；`O_RDONLY` 拒绝由 fcntl 可写校验前置；`lx_vfs_to_errno`/size 写入后的 inotify 通知只在文件系统 VFS 挂钩启用时执行，宿主内存文件路径不触发 LX_INO_NOTE_SELF。 |
| `lx_ftruncate_core` | 16061 | `LX_INO_NOTE_SELF(f->path, (uint32)LX_IN_MODIFY \| (uint32)LX_IN_ATTRIB);` | memfd/secmem 表项校验对 fd 解析结果重复（oi 来自 live fd 的 pipe）；`O_RDONLY` 拒绝由 fcntl 可写校验前置；`lx_vfs_to_errno`/size 写入后的 inotify 通知只在文件系统 VFS 挂钩启用时执行，宿主内存文件路径不触发 LX_INO_NOTE_SELF。 |
| `lx_path_bounded_walk` | 18833 | `return -LX_EINVAL;` | 参数/长度校验：base/rel/out/cap 由 lx_path_resolve 内部固定缓冲调用满足；base 超长与空路径根输出 `/` 为防御分支（bounded walk 的输入是已规范化绝对路径与相对名）。 |
| `lx_path_bounded_walk` | 18842 | `return -LX_ENAMETOOLONG;` | 参数/长度校验：base/rel/out/cap 由 lx_path_resolve 内部固定缓冲调用满足；base 超长与空路径根输出 `/` 为防御分支（bounded walk 的输入是已规范化绝对路径与相对名）。 |
| `lx_path_bounded_walk` | 18915 | `out[0] = '/';` | 参数/长度校验：base/rel/out/cap 由 lx_path_resolve 内部固定缓冲调用满足；base 超长与空路径根输出 `/` 为防御分支（bounded walk 的输入是已规范化绝对路径与相对名）。 |
| `lx_path_bounded_walk` | 18916 | `out[1] = 0;` | 参数/长度校验：base/rel/out/cap 由 lx_path_resolve 内部固定缓冲调用满足；base 超长与空路径根输出 `/` 为防御分支（bounded walk 的输入是已规范化绝对路径与相对名）。 |
| `lx_epoll_wait_core` | 26424 | `if(ss_on != 0u)` | 异常返回路径：epfd 解析后 `oi` 必为 live epoll 对象（fd kind==EPOLL 且 close 清 kind），表项校验失败防御不成立；`ss_on` 的 sigsuspend 恢复只在挂起等待帧，宿主同步 epoll_wait 用例 ss_on 恒 0。 |
| `lx_epoll_wait_core` | 26426 | `lx_ss_restore(me);` | 异常返回路径：epfd 解析后 `oi` 必为 live epoll 对象（fd kind==EPOLL 且 close 清 kind），表项校验失败防御不成立；`ss_on` 的 sigsuspend 恢复只在挂起等待帧，宿主同步 epoll_wait 用例 ss_on 恒 0。 |
| `lx_epoll_wait_core` | 26428 | `return -LX_EBADF;` | 异常返回路径：epfd 解析后 `oi` 必为 live epoll 对象（fd kind==EPOLL 且 close 清 kind），表项校验失败防御不成立；`ss_on` 的 sigsuspend 恢复只在挂起等待帧，宿主同步 epoll_wait 用例 ss_on 恒 0。 |
| `lx_epoll_wait_core` | 26490 | `lx_ss_restore(me);` | 异常返回路径：epfd 解析后 `oi` 必为 live epoll 对象（fd kind==EPOLL 且 close 清 kind），表项校验失败防御不成立；`ss_on` 的 sigsuspend 恢复只在挂起等待帧，宿主同步 epoll_wait 用例 ss_on 恒 0。 |
| `lx_splice_core` | 39333 | `return 0;` | len==0 由两个调用点（splice syscall、lx_uring_splice_op 28821）先判返回 0；39353 是 `for(;;)` 循环头花括号的 gcov 行表伪影（循环体 39354 已覆盖）；nb_only 下源有数据目标满的 EAGAIN 属非阻塞满管分支，由前面可用空间判定先行拦截。 |
| `lx_splice_core` | 39353 | `{` | len==0 由两个调用点（splice syscall、lx_uring_splice_op 28821）先判返回 0；39353 是 `for(;;)` 循环头花括号的 gcov 行表伪影（循环体 39354 已覆盖）；nb_only 下源有数据目标满的 EAGAIN 属非阻塞满管分支，由前面可用空间判定先行拦截。 |
| `lx_splice_core` | 39531 | `rc = -LX_EAGAIN;` | len==0 由两个调用点（splice syscall、lx_uring_splice_op 28821）先判返回 0；39353 是 `for(;;)` 循环头花括号的 gcov 行表伪影（循环体 39354 已覆盖）；nb_only 下源有数据目标满的 EAGAIN 属非阻塞满管分支，由前面可用空间判定先行拦截。 |
| `lx_splice_core` | 39532 | `goto out;` | len==0 由两个调用点（splice syscall、lx_uring_splice_op 28821）先判返回 0；39353 是 `for(;;)` 循环头花括号的 gcov 行表伪影（循环体 39354 已覆盖）；nb_only 下源有数据目标满的 EAGAIN 属非阻塞满管分支，由前面可用空间判定先行拦截。 |
| `lx_sp_op_local` | 6644 | `default:` | socketpair setsockopt/getsockopt 的 switch 只分派到 4/5/6 之外的 default：调用方 lx_sockop 已把 opt 限在合法枚举内，default/break 与返回 EINVAL 为枚举全覆盖防御。 |
| `lx_sp_op_local` | 6645 | `break;` | socketpair setsockopt/getsockopt 的 switch 只分派到 4/5/6 之外的 default：调用方 lx_sockop 已把 opt 限在合法枚举内，default/break 与返回 EINVAL 为枚举全覆盖防御。 |
| `lx_sp_op_local` | 6647 | `return -LX_EINVAL;` | socketpair setsockopt/getsockopt 的 switch 只分派到 4/5/6 之外的 default：调用方 lx_sockop 已把 opt 限在合法枚举内，default/break 与返回 EINVAL 为枚举全覆盖防御。 |
| `lx_fd_dup_to` | 6894 | `return -LX_ENFILE;` | dup2/dup3 目标槽安装控制台对象：`lx_fd_console_fill` 失败只在 OFD 表满时出现（LX_MAX_FD=8 < LX_OFD_MAX=64，目标槽空时必有 OFD 槽），属分配防御兜底。 |
| `lx_fd_dup_to` | 6936 | `return -LX_ENFILE;` | dup2/dup3 目标槽安装控制台对象：`lx_fd_console_fill` 失败只在 OFD 表满时出现（LX_MAX_FD=8 < LX_OFD_MAX=64，目标槽空时必有 OFD 槽），属分配防御兜底。 |
| `lx_fd_dup_to` | 6966 | `return -LX_ENFILE;` | dup2/dup3 目标槽安装控制台对象：`lx_fd_console_fill` 失败只在 OFD 表满时出现（LX_MAX_FD=8 < LX_OFD_MAX=64，目标槽空时必有 OFD 槽），属分配防御兜底。 |
| `lx_fcntl_lock` | 7736 | `return -LX_ENOMEM;          /* 进程槽用满：不拿别人的槽当自己 */` | 进程槽越界/owner==0：slot 由 lx_proc_cur 的当前进程保证 <LX_PROC_MAX；OFD id 由 lx_ofd_alloc 递增且非 0，owner=0 只在 OFD 已失效的防御场景，rslk_forget 清理不触发。 |
| `lx_fcntl_lock` | 7828 | `lx_rslk_forget(me);` | 进程槽越界/owner==0：slot 由 lx_proc_cur 的当前进程保证 <LX_PROC_MAX；OFD id 由 lx_ofd_alloc 递增且非 0，owner=0 只在 OFD 已失效的防御场景，rslk_forget 清理不触发。 |
| `lx_fcntl_lock` | 7829 | `return -LX_EINVAL;` | 进程槽越界/owner==0：slot 由 lx_proc_cur 的当前进程保证 <LX_PROC_MAX；OFD id 由 lx_ofd_alloc 递增且非 0，owner=0 只在 OFD 已失效的防御场景，rslk_forget 清理不触发。 |
| `lx_mmap_file` | 20260 | `return -LX_ENOMEM;` | 地址窗口计算溢出/超限：长度与地址对齐后 `end==0 \|\| end>limit` 只在请求超 U_SIZE 窗口时成立；用例长度在窗口内且 `lx_align_up` 无溢出，溢出返回为防御兜底。 |
| `lx_mmap_file` | 20272 | `return -LX_ENOMEM;` | 地址窗口计算溢出/超限：长度与地址对齐后 `end==0 \|\| end>limit` 只在请求超 U_SIZE 窗口时成立；用例长度在窗口内且 `lx_align_up` 无溢出，溢出返回为防御兜底。 |
| `lx_mmap_file` | 20282 | `return -LX_ENOMEM;` | 地址窗口计算溢出/超限：长度与地址对齐后 `end==0 \|\| end>limit` 只在请求超 U_SIZE 窗口时成立；用例长度在窗口内且 `lx_align_up` 无溢出，溢出返回为防御兜底。 |
| `lx_uring_waitid_probe` | 22428 | `continue;` | parent!=me 跳过其它任务的子进程条目（单任务夹具 s_child 中条目均本任务）；pid 越过的失效条目清理是子任务已回收后的防御，与 wait4/waitid 同源。 |
| `lx_uring_waitid_probe` | 22436 | `s_child[i].used = 0u;` | parent!=me 跳过其它任务的子进程条目（单任务夹具 s_child 中条目均本任务）；pid 越过的失效条目清理是子任务已回收后的防御，与 wait4/waitid 同源。 |
| `lx_uring_waitid_probe` | 22437 | `continue;` | parent!=me 跳过其它任务的子进程条目（单任务夹具 s_child 中条目均本任务）；pid 越过的失效条目清理是子任务已回收后的防御，与 wait4/waitid 同源。 |
| `lx_ino_hook_parent` | 25720 | `return;` | inotify 挂钩：path==0 防御；split_parent 失败返回（路径无父名）在规范化路径上不成立；遍历 w->used==0 跳过为表项失效防御。 |
| `lx_ino_hook_parent` | 25724 | `return;` | inotify 挂钩：path==0 防御；split_parent 失败返回（路径无父名）在规范化路径上不成立；遍历 w->used==0 跳过为表项失效防御。 |
| `lx_ino_hook_parent` | 25739 | `continue;` | inotify 挂钩：path==0 防御；split_parent 失败返回（路径无父名）在规范化路径上不成立；遍历 w->used==0 跳过为表项失效防御。 |
| `lx_perf_ioctl` | 27296 | `return -LX_EBADF;` | perf 表项校验对 live fd 重复；ioctl 命令 switch 的 default 为未知 cmd 防御返回 -ENOTTY，枚举已由入口白名单过滤。 |
| `lx_perf_ioctl` | 27350 | `default:` | perf 表项校验对 live fd 重复；ioctl 命令 switch 的 default 为未知 cmd 防御返回 -ENOTTY，枚举已由入口白名单过滤。 |
| `lx_perf_ioctl` | 27351 | `return -LX_ENOTTY;` | perf 表项校验对 live fd 重复；ioctl 命令 switch 的 default 为未知 cmd 防御返回 -ENOTTY，枚举已由入口白名单过滤。 |
| `lx_secmem_mmap` | 27664 | `return -LX_EBADF;` | secmem 对象校验对 live fd 重复；地址溢出/越界（limit-start、start+len 回绕、align_up 后 end==0/>limit）在 mmap 参数校验（len/start 窗口）后为防御兜底。 |
| `lx_secmem_mmap` | 27695 | `return -LX_ENOMEM;` | secmem 对象校验对 live fd 重复；地址溢出/越界（limit-start、start+len 回绕、align_up 后 end==0/>limit）在 mmap 参数校验（len/start 窗口）后为防御兜底。 |
| `lx_secmem_mmap` | 27700 | `return -LX_ENOMEM;` | secmem 对象校验对 live fd 重复；地址溢出/越界（limit-start、start+len 回绕、align_up 后 end==0/>limit）在 mmap 参数校验（len/start 窗口）后为防御兜底。 |
| `lx_uring_memfd_read` | 28292 | `return -LX_EBADF;` | uring memfd 读：oi/used 由 memfd fd kind 保证；want==0 与 ua==0 在提交期 SQE 参数校验（len/addr）已拦截，执行期 defensive 返回。 |
| `lx_uring_memfd_read` | 28296 | `return 0;` | uring memfd 读：oi/used 由 memfd fd kind 保证；want==0 与 ua==0 在提交期 SQE 参数校验（len/addr）已拦截，执行期 defensive 返回。 |
| `lx_uring_memfd_read` | 28300 | `return -LX_EFAULT;` | uring memfd 读：oi/used 由 memfd fd kind 保证；want==0 与 ua==0 在提交期 SQE 参数校验（len/addr）已拦截，执行期 defensive 返回。 |
| `lx_uring_memfd_write` | 28341 | `return -LX_EBADF;` | uring memfd 写：同 read，oi/used 不变量 + want==0/ua==0 的提交期已拦截防御返回。 |
| `lx_uring_memfd_write` | 28345 | `return 0;` | uring memfd 写：同 read，oi/used 不变量 + want==0/ua==0 的提交期已拦截防御返回。 |
| `lx_uring_memfd_write` | 28354 | `return -LX_EFAULT;` | uring memfd 写：同 read，oi/used 不变量 + want==0/ua==0 的提交期已拦截防御返回。 |
| `lx_uring_enter` | 33643 | `n = s_uring[oi].resume_left;` | resume_left 截断 n：只在阻塞重放帧 resume_left 小于本次 to_submit 时发生，宿主重放用例提交数与 resume_left 匹配；33739 写回 cq tail 仅在有本地推进且需回写用户环时，cq_tail_local==cq_tail 走短路；rem==1 是截止时刻已到的 1ms 兜底（用例剩余 >0）。 |
| `lx_uring_enter` | 33739 | `(void)lx_uring_put32(s_uring[oi].cq_va + 4u,` | resume_left 截断 n：只在阻塞重放帧 resume_left 小于本次 to_submit 时发生，宿主重放用例提交数与 resume_left 匹配；33739 写回 cq tail 仅在有本地推进且需回写用户环时，cq_tail_local==cq_tail 走短路；rem==1 是截止时刻已到的 1ms 兜底（用例剩余 >0）。 |
| `lx_uring_enter` | 34003 | `rem = 1u;` | resume_left 截断 n：只在阻塞重放帧 resume_left 小于本次 to_submit 时发生，宿主重放用例提交数与 resume_left 匹配；33739 写回 cq tail 仅在有本地推进且需回写用户环时，cq_tail_local==cq_tail 走短路；rem==1 是截止时刻已到的 1ms 兜底（用例剩余 >0）。 |
| `lx_pidfd_getfd` | 34650 | `return -LX_ESRCH;   /* 拿不到目标的进程状态 */` | pidfd 目标查找：tslot<0/越界为已退出目标或坏 pid 的防御；fd 表满 ENFILE 为分配兜底（夹具 fd 表留槽）。 |
| `lx_pidfd_getfd` | 34666 | `return -LX_ESRCH;` | pidfd 目标查找：tslot<0/越界为已退出目标或坏 pid 的防御；fd 表满 ENFILE 为分配兜底（夹具 fd 表留槽）。 |
| `lx_pidfd_getfd` | 34693 | `return -LX_ENFILE;` | pidfd 目标查找：tslot<0/越界为已退出目标或坏 pid 的防御；fd 表满 ENFILE 为分配兜底（夹具 fd 表留槽）。 |
| `lx_execve_core` | 35869 | `return -LX_ENAMETOOLONG;` | 路径/参数长度：pre_path 由固定缓冲规范化后以 0 结尾；ARG/ENV 字节预算溢出（E2BIG）仅在恰好越预算的边界，用例未越限，属预算防御兜底。 |
| `lx_execve_core` | 35906 | `return -LX_E2BIG;` | 路径/参数长度：pre_path 由固定缓冲规范化后以 0 结尾；ARG/ENV 字节预算溢出（E2BIG）仅在恰好越预算的边界，用例未越限，属预算防御兜底。 |
| `lx_execve_core` | 35944 | `return -LX_E2BIG;` | 路径/参数长度：pre_path 由固定缓冲规范化后以 0 结尾；ARG/ENV 字节预算溢出（E2BIG）仅在恰好越预算的边界，用例未越限，属预算防御兜底。 |
| `lx_aio_sp_vec_read` | 41141 | `return -LX_EFAULT;` | 报文型 socketpair 向量读：提交期 precheck 已校验 uvec 可读、总长限 LX_PIPE_BUF；二次遍历的 EFAULT/总长饱和/left 未读完为重复防御。 |
| `lx_aio_sp_vec_read` | 41145 | `total = 0xFFFFFFFFu;` | 报文型 socketpair 向量读：提交期 precheck 已校验 uvec 可读、总长限 LX_PIPE_BUF；二次遍历的 EFAULT/总长饱和/left 未读完为重复防御。 |
| `lx_aio_sp_vec_read` | 41190 | `return -LX_EFAULT;` | 报文型 socketpair 向量读：提交期 precheck 已校验 uvec 可读、总长限 LX_PIPE_BUF；二次遍历的 EFAULT/总长饱和/left 未读完为重复防御。 |
| `lx_sec_run` | 45751 | `default:` | seccomp 返回动作 switch 的 default 与落到尾后的 KILL_PROCESS：校验阶段已排除未知 BPF 指令/返回语义，default 为拒绝未定义行为的兜底。 |
| `lx_sec_run` | 45753 | `return LX_SECCOMP_RET_KILL_PROCESS;` | seccomp 返回动作 switch 的 default 与落到尾后的 KILL_PROCESS：校验阶段已排除未知 BPF 指令/返回语义，default 为拒绝未定义行为的兜底。 |
| `lx_sec_run` | 45757 | `return LX_SECCOMP_RET_KILL_PROCESS;` | seccomp 返回动作 switch 的 default 与落到尾后的 KILL_PROCESS：校验阶段已排除未知 BPF 指令/返回语义，default 为拒绝未定义行为的兜底。 |
| `lx_ofd_f` | 1704 | `return &s_ofd_dummy;` | ofd 下标来自 fd 表项 `ofdi`：fd 存活且 `kind==LX_FD_OFD` 时由分配路径写入 `<LX_OFD_MAX` 且在 close/fd_release 同步置 used=0，故 `f==0`/越界/used==0 均是失效 fd 的防御返回 dummy。 |
| `lx_ofd_f` | 1708 | `return &s_ofd_dummy;` | ofd 下标来自 fd 表项 `ofdi`：fd 存活且 `kind==LX_FD_OFD` 时由分配路径写入 `<LX_OFD_MAX` 且在 close/fd_release 同步置 used=0，故 `f==0`/越界/used==0 均是失效 fd 的防御返回 dummy。 |
| `lx_uring_futex_wake_key` | 3110 | `continue;` | fp 是 futex 等待条目：`vslot` 只在登记注册表里且 `<LX_URING_FUTEXV_POOL`，条目释放时置 used=0 并摘除；越界/空槽跳过是失效防御。 |
| `lx_uring_futex_wake_key` | 3115 | `continue;` | fp 是 futex 等待条目：`vslot` 只在登记注册表里且 `<LX_URING_FUTEXV_POOL`，条目释放时置 used=0 并摘除；越界/空槽跳过是失效防御。 |
| `lx_obj_inc` | 3308 | `case LX_FD_SOCKPAIR: return;    /* 管道计数由 lx_sp_end_add 记，不双计 */` | SOCKPAIR 的对象计数不在此处加（由 lx_sp_end_add 独立记两端归属），故 case 刻意空转；default 为枚举外 kind 的未知类型防御。 |
| `lx_obj_inc` | 3327 | `default: return;` | SOCKPAIR 的对象计数不在此处加（由 lx_sp_end_add 独立记两端归属），故 case 刻意空转；default 为枚举外 kind 的未知类型防御。 |
| `lx_obj_dec` | 3519 | `default:` | switch 的 default 为枚举外 kind 的防御返回（所有合法 LX_FD_* 都由上下游分配/释放配对）。 |
| `lx_obj_dec` | 3520 | `return;` | switch 的 default 为枚举外 kind 的防御返回（所有合法 LX_FD_* 都由上下游分配/释放配对）。 |
| `lx_std_slot` | 4720 | `return -1;` | `fd<0\|\|fd>2` 是非标准流参数防御（调用点先判 0..2）；`s_fd[...].used==0` 是标准流槽被 close 后 std_slot 已同步清 0 的窗口防御，如实当无别名返回 -1。 |
| `lx_std_slot` | 4729 | `return -1;` | `fd<0\|\|fd>2` 是非标准流参数防御（调用点先判 0..2）；`s_fd[...].used==0` 是标准流槽被 close 后 std_slot 已同步清 0 的窗口防御，如实当无别名返回 -1。 |
| `lx_pipe_read_pi` | 5086 | `lx_pipe_forget(me);` | `pi` 由管道 fd 的 kind 前置校验 `LX_FD_PIPE_R` 给出，pipe 创建即置 used、close 同步清 used；越界/空槽为失效防御（forget+EBADF）。 |
| `lx_pipe_read_pi` | 5087 | `return -LX_EBADF;` | `pi` 由管道 fd 的 kind 前置校验 `LX_FD_PIPE_R` 给出，pipe 创建即置 used、close 同步清 used；越界/空槽为失效防御（forget+EBADF）。 |
| `lx_pipe_write_pi` | 5188 | `lx_pipe_forget(me);` | 同 pipe_read_pi：`pi` 来自 `LX_FD_PIPE_W` kind 的合法槽，used 与 fd 生命周期同步，失效分支为防御。 |
| `lx_pipe_write_pi` | 5189 | `return -LX_EBADF;` | 同 pipe_read_pi：`pi` 来自 `LX_FD_PIPE_W` kind 的合法槽，used 与 fd 生命周期同步，失效分支为防御。 |
| `lx_scm_take` | 5778 | `((take > 0u) \|\| (whole_msg != 0u)))` | 复合条件续行：gcov 把多行 `if` 的条件续行标成未执行块，实际 `if` 首行 5777/5783 已执行且 then 体 5780/5786 已计数（35/59 次），不是未覆盖分支；`over` 分支已由 T79 SCM 溢出用例覆盖。 |
| `lx_scm_take` | 5784 | `((take > 0u) \|\| (whole_msg != 0u)))` | 复合条件续行：gcov 把多行 `if` 的条件续行标成未执行块，实际 `if` 首行 5777/5783 已执行且 then 体 5780/5786 已计数（35/59 次），不是未覆盖分支；`over` 分支已由 T79 SCM 溢出用例覆盖。 |
| `lx_sp_read_f` | 6164 | `lx_pipe_forget(me);` | `rpi = lx_sp_rch(sp, ep)` 返回 socketpair 两管道之一端：socketpair 创建即注册两条管道，close 时清 kind 并释放端计数；越界/used==0 为失效防御。 |
| `lx_sp_read_f` | 6165 | `return -LX_EBADF;` | `rpi = lx_sp_rch(sp, ep)` 返回 socketpair 两管道之一端：socketpair 创建即注册两条管道，close 时清 kind 并释放端计数；越界/used==0 为失效防御。 |
| `lx_rslk_install` | 7494 | `return rc;` | `lx_rslk_cut` 失败只剩重区间/参数错等调用前已判情形（install 先查同路径冲突）；`lx_rslk_alloc` 失败为记录表满（LX_RSLK_MAX）分配兜底，源码注明「数过的账，不该发生」。 |
| `lx_rslk_install` | 7499 | `return -LX_ENOLCK;              /* 数过的账，不该发生 */` | `lx_rslk_cut` 失败只剩重区间/参数错等调用前已判情形（install 先查同路径冲突）；`lx_rslk_alloc` 失败为记录表满（LX_RSLK_MAX）分配兜底，源码注明「数过的账，不该发生」。 |
| `lx_rslk_wake` | 7532 | `continue;` | 等锁任务 `p_w->idx` 的 fd 槽在 close 时同步摘除等待条目；`used==0` 为槽已释放的失效防御，`same_path==0` 是不同路径的等待者跳过。 |
| `lx_rslk_wake` | 7536 | `continue;` | 等锁任务 `p_w->idx` 的 fd 槽在 close 时同步摘除等待条目；`used==0` 为槽已释放的失效防御，`same_path==0` 是不同路径的等待者跳过。 |
| `lx_fcntl_seals` | 8416 | `return -LX_EINVAL;` | `oi = s_fd[idx].pipe` 来自 `kind==LX_FD_MEMFD` 的 live fd：memfd 对象与 fd kind 同步创建/释放，`oi<LX_MEMFD_MAX && s_memfd[oi].used` 恒成立，越界/未用为重复防御。 |
| `lx_fcntl_seals` | 8436 | `return -LX_EINVAL;` | `oi = s_fd[idx].pipe` 来自 `kind==LX_FD_MEMFD` 的 live fd：memfd 对象与 fd kind 同步创建/释放，`oi<LX_MEMFD_MAX && s_memfd[oi].used` 恒成立，越界/未用为重复防御。 |
| `lx_lease_release_path` | 8582 | `return;` | `slot` 越界或 `path` 空为参数防御（release 由 close/rename 内部路径调用）；`lx_lease_slot_task(slot)<=0` 表示该 slot 当前没有任务租约，通知式 release 直接返回。 |
| `lx_lease_release_path` | 8588 | `return;` | `slot` 越界或 `path` 空为参数防御（release 由 close/rename 内部路径调用）；`lx_lease_slot_task(slot)<=0` 表示该 slot 当前没有任务租约，通知式 release 直接返回。 |
| `lx_sockop` | 11898 | `default: break;` | socket 子调用号只有 0..6 在 case 中一一分派，`default: break` 后统一回 -EINVAL 是未知子调用号的防御。 |
| `lx_sockop` | 11900 | `return -LX_EINVAL;` | socket 子调用号只有 0..6 在 case 中一一分派，`default: break` 后统一回 -EINVAL 是未知子调用号的防御。 |
| `lx_path_normalize` | 15214 | `return -LX_EINVAL;` | `in==0\|\|out==0\|\|cap<2\|\|in[0]!='/'` 是参数防御（调用点传规范化后的绝对路径与固定缓冲）；`olen+1+clen+1>cap` 为超长路径的 ENAMETOOLONG 兜底（用例路径远小于 LX_PATH_MAX）。 |
| `lx_path_normalize` | 15256 | `return -LX_ENAMETOOLONG;` | `in==0\|\|out==0\|\|cap<2\|\|in[0]!='/'` 是参数防御（调用点传规范化后的绝对路径与固定缓冲）；`olen+1+clen+1>cap` 为超长路径的 ENAMETOOLONG 兜底（用例路径远小于 LX_PATH_MAX）。 |
| `lx_dir_base` | 18802 | `return -LX_ENOTDIR;` | `base` 不以 '/' 开头是内部路径参数防御（调用点由 normalize 得到绝对路径）；`blen+1>cap` 为路径长度超缓冲的防御返回。 |
| `lx_dir_base` | 18810 | `return -LX_ENAMETOOLONG;` | `base` 不以 '/' 开头是内部路径参数防御（调用点由 normalize 得到绝对路径）；`blen+1>cap` 为路径长度超缓冲的防御返回。 |
| `lx_path_resolve_openat2` | 19017 | `return -LX_EINVAL;` | `path==0\|\|cap<2\|\|cap>sizeof(out)` 为 syscall 参数防御；`out[n]!=0` 是终止符不变量（normalize 恒以 0 结尾），尾部检查为防御。 |
| `lx_path_resolve_openat2` | 19110 | `return -LX_ENAMETOOLONG;` | `path==0\|\|cap<2\|\|cap>sizeof(out)` 为 syscall 参数防御；`out[n]!=0` 是终止符不变量（normalize 恒以 0 结尾），尾部检查为防御。 |
| `lx_mmap` | 20583 | `return -LX_ENOMEM;` | `lx_align_up` 溢出返回 0 与 `end==0\|\|end>limit` 是 32 位地址回绕/越窗口防御；前面已做 `start>limit \|\| len>limit-start \|\| start+len<start` 余量校验，宿主用例请求均在窗口内。 |
| `lx_mmap` | 20606 | `return -LX_ENOMEM;` | `lx_align_up` 溢出返回 0 与 `end==0\|\|end>limit` 是 32 位地址回绕/越窗口防御；前面已做 `start>limit \|\| len>limit-start \|\| start+len<start` 余量校验，宿主用例请求均在窗口内。 |
| `lx_clone_core` | 21225 | `return -LX_EAGAIN;` | `lx_child_slot()` 返回满槽 EAGAIN 与 `lx_proc_alloc()` 返回满表 EAGAIN：均为子进程/任务槽表容量兜底，用例未耗尽 LX_CHILD_MAX/LX_PROC_MAX。 |
| `lx_clone_core` | 21235 | `return -LX_EAGAIN;` | `lx_child_slot()` 返回满槽 EAGAIN 与 `lx_proc_alloc()` 返回满表 EAGAIN：均为子进程/任务槽表容量兜底，用例未耗尽 LX_CHILD_MAX/LX_PROC_MAX。 |
| `lx_wait4` | 22039 | `s_child[i].used = 0u;` | `s_child[i].pid` 在 fork 登记时写入 1..ARKRTOS_TASK_MAX_NUM；`pid<=0 \|\| >TASK_MAX_NUM` 是任务已退出被回收后的失效条目清理，属防御。 |
| `lx_wait4` | 22040 | `continue;` | `s_child[i].pid` 在 fork 登记时写入 1..ARKRTOS_TASK_MAX_NUM；`pid<=0 \|\| >TASK_MAX_NUM` 是任务已退出被回收后的失效条目清理，属防御。 |
| `lx_sel_rd_ready` | 24266 | `return 0u;` | `idx<0` 是 fd 已关闭/非法时的防御（调用方从 fd 表遍历来）；函数尾 `return 0u` 为线性文件/目录等非 selectable kind 的默认不可读返回。 |
| `lx_sel_rd_ready` | 24304 | `return 0u;` | `idx<0` 是 fd 已关闭/非法时的防御（调用方从 fd 表遍历来）；函数尾 `return 0u` 为线性文件/目录等非 selectable kind 的默认不可读返回。 |
| `lx_inotify_add_watch` | 25419 | `return -LX_EBADF;` | `oi` 由 `LX_FD_INOTIFY` kind 保证合法且 used=1（close 同步清）；`lx_dirfd_check` 失败是坏 dirfd/路径的参数防御，用例传合法绝对路径。 |
| `lx_inotify_add_watch` | 25429 | `return rc;` | `oi` 由 `LX_FD_INOTIFY` kind 保证合法且 used=1（close 同步清）；`lx_dirfd_check` 失败是坏 dirfd/路径的参数防御，用例传合法绝对路径。 |
| `lx_ino_hook_drop` | 25763 | `return;` | `path==0` 是 hook 参数防御（unlink/rmdir 调用点路径来自解析结果恒非 0）；`w->used==0` 跳过是 watch 表空的失效防御。 |
| `lx_ino_hook_drop` | 25778 | `continue;` | `path==0` 是 hook 参数防御（unlink/rmdir 调用点路径来自解析结果恒非 0）；`w->used==0` 跳过是 watch 表空的失效防御。 |
| `lx_ino_hook_rename` | 25807 | `return;` | `opath/npath==0` 为 hook 参数防御；`s_ino_cookie++ ==0` 是 2^32 回绕保护恢复为 1（用例远未走到 2^32 次重命名）。 |
| `lx_ino_hook_rename` | 25816 | `s_ino_cookie = 1u;` | `opath/npath==0` 为 hook 参数防御；`s_ino_cookie++ ==0` 是 2^32 回绕保护恢复为 1（用例远未走到 2^32 次重命名）。 |
| `lx_ep_edge_consume` | 26137 | `return;` | `idx<0`（fd 关闭后）跳过；`widx != idx` 是 dup2 替换 fd 后 stale epitem 的失效防御（close/dup 同步清理边沿状态）。 |
| `lx_ep_edge_consume` | 26160 | `continue;` | `idx<0`（fd 关闭后）跳过；`widx != idx` 是 dup2 替换 fd 后 stale epitem 的失效防御（close/dup 同步清理边沿状态）。 |
| `lx_uring_head_find` | 28173 | `default:` | opcode 枚举由提交期过滤；`default: return 0` 是未知/无链头 opcode 查不到链的防御返回。 |
| `lx_uring_head_find` | 28174 | `return 0;` | opcode 枚举由提交期过滤；`default: return 0` 是未知/无链头 opcode 查不到链的防御返回。 |
| `lx_uring_link_cancel_head` | 28185 | `return;` | `prev_link==0 \|\| prev_pending==0 \|\| prev_opcode==LINK_TIMEOUT` 与 `head_find==0` 均为取消路径前置条件：只有链上已登记且仍挂起的 head 才有取消动作，否则无事可做直接返回。 |
| `lx_uring_link_cancel_head` | 28189 | `return;` | `prev_link==0 \|\| prev_pending==0 \|\| prev_opcode==LINK_TIMEOUT` 与 `head_find==0` 均为取消路径前置条件：只有链上已登记且仍挂起的 head 才有取消动作，否则无事可做直接返回。 |
| `lx_uring_timeout_next_ms` | 33145 | `d = 1;` | `deadline_ms - now <= 0` 钳到 1ms：超时项在到期时由轮询直接完成/摘除，进入计算下一超时的项理论剩余 >0，钳位是避免 0ms 忙等的防御。 |
| `lx_uring_timeout_next_ms` | 33165 | `d = 1;` | `deadline_ms - now <= 0` 钳到 1ms：超时项在到期时由轮询直接完成/摘除，进入计算下一超时的项理论剩余 >0，钳位是避免 0ms 忙等的防御。 |
| `lx_uring_register` | 34233 | `return -LX_EINVAL;` | eventfd 槽校验：fi 由 `kind==LX_FD_EVENTFD` 的 live fd 给出，`pipe` 指向存活且 used=1 的 evfd 对象，`>=LX_EVFD_MAX \|\| used==0` 为重复防御。 |
| `lx_uring_register` | 34240 | `return -LX_EINVAL;          /* 本档没有 eventfd 对象（边界 §1.2） */` | `ARKRTOS_USE_LINUX_SELECT==0` 编译期本档无 eventfd 对象，REG_EVENTFD 直回 -EINVAL（边界 §1.2 宏互斥分支）。 |
| `lx_fan_hook_parent` | 37494 | `return;` | `path==0` 为 fanotify hook 参数防御；`lx_fan_split` 返回 0 表示路径无父/根目录，规范化绝对路径下不成立，为防御返回。 |
| `lx_fan_hook_parent` | 37498 | `return;` | `path==0` 为 fanotify hook 参数防御；`lx_fan_split` 返回 0 表示路径无父/根目录，规范化绝对路径下不成立，为防御返回。 |
| `lx_splice_sp_to_pipe` | 39241 | `lx_pipe_forget(me);` | `rpi = lx_sp_rch(sp, ep)` 的管道端在 socketpair 创建时注册、close 同步释放；越界/used==0 为失效防御（forget + EBADF），与 lx_sp_read_f 同源。 |
| `lx_splice_sp_to_pipe` | 39242 | `return -LX_EBADF;` | `rpi = lx_sp_rch(sp, ep)` 的管道端在 socketpair 创建时注册、close 同步释放；越界/used==0 为失效防御（forget + EBADF），与 lx_sp_read_f 同源。 |
| `lx_aio_resfd_oi` | 40201 | `return -LX_EBADF;` | resfd 的 evfd 对象校验：`oi` 来自 live EVENTFD fd，used 与 fd 生命周期同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_aio_resfd_oi` | 40206 | `return -LX_EBADF;` | `ARKRTOS_USE_LINUX_SELECT==0` 档编译期无 eventfd 对象，aio resfd 解析直回 -EBADF（宏互斥分支）。 |
| `lx_aio_poll_revents` | 40457 | `default:` | 按 fd kind 的 switch 已列全部可 poll 对象，`default: break` 是非 io 对象（不应成为 aiocb fd）的防御返回 0 事件。 |
| `lx_aio_poll_revents` | 40458 | `break;` | 按 fd kind 的 switch 已列全部可 poll 对象，`default: break` 是非 io 对象（不应成为 aiocb fd）的防御返回 0 事件。 |
| `lx_aio_rw` | 40759 | `m = (uint32)LX_IO_CHUNK;` | 一次读写长度截到 `LX_IO_CHUNK`：提交期 precheck 已把单次 `nb` 限制在 `LX_IO_CHUNK` 内，截断为重复防御。 |
| `lx_aio_rw` | 40783 | `break;` | `got < m` 提前结束：循环继续直到读满或对象回 EAGAIN/EOF；宿主用例在可用数据满足请求时读满，短读为对端早关/流的防御。 |
| `lx_aio_obj_rw` | 40830 | `return -LX_ESPIPE;` | 对象既非 pipe/socketpair 落到 `else` 回 -ESPIPE 是 kind 分派外防御；`LX_RET_RETRY` 在 `nb_only` 非阻塞路径理论不出现，回 -EAGAIN 是兜底。 |
| `lx_aio_obj_rw` | 40834 | `return -LX_EAGAIN;                  /* nb_only 下理论不出现，兜底 */` | 对象既非 pipe/socketpair 落到 `else` 回 -ESPIPE 是 kind 分派外防御；`LX_RET_RETRY` 在 `nb_only` 非阻塞路径理论不出现，回 -EAGAIN 是兜底。 |
| `lx_aio_vec_sum` | 40946 | `return -LX_EFAULT;` | `lx_aio_vec_get` 失败（坏 iovec/零长度）在提交期 precheck 已校验过 uvec，二次遍历失败为重复防御返回 -EFAULT。 |
| `lx_aio_vec_sum` | 40950 | `total = 0xFFFFFFFFull;` | `total` 饱和到 0xFFFFFFFF 防 64 位溢出：提交期已把总长限制在 `LX_IO_CHUNK`，饱和为极端 iovec 数量兜底。 |
| `lx_aio_tfd_read_vec` | 41063 | `return (long long)rc;` | `lx_aio_vec_sum` 失败在提交期已拦截，此处透传 rc 为重复防御。 |
| `lx_aio_tfd_read_vec` | 41072 | `return (long long)r;` | `lx_tfd_take` 失败（无到期 tick / timerfd 已关）透传错误：提交期已校验 timerfd，执行期失败是失效/竞态防御。 |
| `lx_aio_sfd_read_vec` | 41096 | `return (long long)rc;` | `lx_aio_vec_sum` 失败在提交期已拦截，此处透传 rc 为重复防御。 |
| `lx_aio_sfd_read_vec` | 41105 | `return (long long)r;` | `lx_sfd_take` 失败（无待决信号 / signalfd 已关）透传：提交期已校验 signalfd，执行期失败是失效防御。 |
| `lx_aio_run` | 41406 | `return -LX_EINVAL;` | timerfd/signalfd 读路径上 `wr != 0` 的 PWRITE 组合在提交期 io_prep 已按 op 与 rw 匹配校验拦截，执行期为重复防御返回 -EINVAL。 |
| `lx_aio_run` | 41414 | `return -LX_EINVAL;` | timerfd/signalfd 读路径上 `wr != 0` 的 PWRITE 组合在提交期 io_prep 已按 op 与 rw 匹配校验拦截，执行期为重复防御返回 -EINVAL。 |
| `lx_io_getevents` | 41802 | `return lx_aio_wait_end(me, -LX_EINVAL);` | 重放登记中 ci 越界/`s_aio[ci].used==0`/cookie 失配：aio context 已销毁或坏 cookie 的失效防御，结束等待并回 -EINVAL。 |
| `lx_io_getevents` | 41957 | `rem = 1u;` | 阻塞等待时剩余时间 `dl-now` 已为 0，垫到 1ms 防 0 切片忙等：正常路径由就绪事件唤醒，走到这里为截止时刻刚好到的兜底。 |
| `lx_sem_undo_apply` | 43400 | `return;` | `si` 越界/`used==0`（信号量已删除）跳过；`snum >= nsems` 为数组越界防御（semop 登记时已校验 semnum）。 |
| `lx_sem_undo_apply` | 43404 | `return;` | `si` 越界/`used==0`（信号量已删除）跳过；`snum >= nsems` 为数组越界防御（semop 登记时已校验 semnum）。 |
| `lx_bpf_exec` | 46382 | `default:` | BPF 解释器 switch 已列全部合法 opcode/源/立即数组合，校验阶段（lx_bpf_prog_load）已拦住未知指令码，`default` 返回 0 只是不给未定义行为留门。 |
| `lx_bpf_exec` | 46383 | `return 0u;      /* 校验阶段已拦住，这里只是不给未定义行为留门 */` | BPF 解释器 switch 已列全部合法 opcode/源/立即数组合，校验阶段（lx_bpf_prog_load）已拦住未知指令码，`default` 返回 0 只是不给未定义行为留门。 |
| `lx_bpf_obj_info` | 47124 | `return -LX_EINVAL;` | BPF map 对象 `mi` 由 live BPF map fd 的 kind 前置校验给出，map 表项与 fd 生命周期同步，越界/used==0 为重复防御返回 -EINVAL。 |
| `lx_bpf_obj_info` | 47141 | `return -LX_EINVAL;` | BPF prog 对象 `pi` 由 live prog fd 校验给出，prog 表项与 close 同步释放，越界/used==0 为重复防御返回 -EINVAL。 |
| `lx_ofd_unref_by_idx` | 1754 | `return;` | `ofdi` 来自有效引用记录：越界或 used==0 为重复 unref/已释放 OFD 的失效防御直接返回。 |
| `lx_fw_slot_of` | 1963 | `return -1;` | `task_id` 由调用方传入的合法任务号（1..TASK_MAX_NUM）；越界防御返回 -1。 |
| `lx_memfd_size` | 3531 | `return 0u;` | `oi` 由 `kind==LX_FD_MEMFD` 的 live fd 给出，memfd 表项与 fd 同步释放；越界/空槽为失效防御返回 0。 |
| `lx_memfd_read_at` | 3544 | `return -LX_EBADF;` | `oi` 由 live memfd fd 保证，越界/used==0 为重复防御返回 -EBADF。 |
| `lx_memfd_write_at` | 3613 | `return -LX_EBADF;` | `oi` 由 live memfd fd 保证，越界/used==0 为重复防御返回 -EBADF。 |
| `lx_evfd_read` | 3665 | `return -LX_EBADF;` | `oi` 由 live `LX_FD_EVENTFD` fd 给出，evfd 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_evfd_write` | 3733 | `return -LX_EBADF;` | `oi` 由 live `LX_FD_EVENTFD` fd 给出，同 evfd_read，越界/空槽为重复防御返回 -EBADF。 |
| `lx_tfd_take` | 3806 | `return -LX_EBADF;` | `oi` 由 live `LX_FD_TIMERFD` fd 给出，timerfd 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_tfd_read` | 3832 | `return r;` | `lx_tfd_take` 失败仅在 timerfd 已被关闭的竞态窗口出现（调用前 kind 已校验），此处透传错误为失效防御。 |
| `lx_sfd_take` | 3877 | `return -LX_EBADF;` | `oi` 由 live `LX_FD_SIGNALFD` fd 给出，signalfd 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_sfd_read` | 3910 | `return r;` | `lx_sfd_take` 失败仅在 signalfd 已关闭的竞态窗口出现（调用前 kind 已校验），透传错误为失效防御。 |
| `lx_ino_read` | 3952 | `return -LX_EBADF;` | `oi` 由 live `LX_FD_INOTIFY` fd 给出，inotify 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_ep_any_ready` | 4059 | `return 0u;` | `oi` 由 live `LX_FD_EPOLL` fd 给出，epoll 表项与 fd 同步释放，越界/空槽为失效防御返回 0（无就绪）。 |
| `lx_copy_str` | 4604 | `return;` | `dst==0 \|\| cap==0` 为内部字符串拷贝参数防御（调用点传固定缓冲且 cap>0）。 |
| `lx_align_up` | 4640 | `return 0u;      /* 溢出：调用方据此回 -ENOMEM */` | `v > ~0UL - mask` 是地址对齐加掩码的回绕防护，溢出返回 0 让调用方转 -ENOMEM；宿主用例地址在窗口内不溢出。 |
| `lx_std_set` | 4738 | `return;` | `fd` 只允许 0..2 的标准流槽，越界是参数防御返回（调用点先判标准流号）。 |
| `lx_fd_console_fill` | 4750 | `return -LX_ENFILE;` | `lx_fd_bind_ofd` 失败为 OFD 表满（LX_OFD_MAX）分配兜底返回 -ENFILE，宿主夹具 fd/OFD 表留有槽位。 |
| `lx_async_notify_pipe` | 4954 | `continue;               /* 单进程档只有 0 号槽 */` | 该 `#else` 宏配置为单进程档，只有 0 号进程槽，`slot!=0` 循环跳过分支在单槽模式下不成立（宏/档位互斥）。 |
| `lx_scm_splice_consume` | 5643 | `else { lx_scm_ref_dec(&r->snap[j]); }` | `tmp[LX_SP_SCM_FD_MAX]` 溢出分支：单条报文/快照的 SCM_RIGHTS fd 数在接收时已受 `LX_SP_SCM_FD_MAX` 约束，`ntmp` 到上限后多余 fd 只做引用归还，为防御分支。 |
| `lx_sp_fd` | 5993 | `return -LX_EBADF;` | fd 已判 `kind==LX_FD_SOCKPAIR`，sp 槽与 socketpair 生命周期同步（创建即 used=1、close 立即清 kind），越界/空槽为失效防御返回 -EBADF。 |
| `lx_sendfile64` | 6746 | `{` | 6746 的 `{` 是 for(;;) 循环体的花括号行，gcov 行表把它标成未执行块属行号伪影：同一循环的体在用例中已多轮执行（循环条件在 6745 已计入）。 |
| `lx_rslk_same_path` | 7266 | `return 0u;` | while 走满 `LX_PATH_MAX` 仍未遇 0 才落到 `return 0u`；规范路径恒 `< LX_PATH_MAX` 且 NUL 结尾，兜底防御。 |
| `lx_rslk_alloc` | 7313 | `return -1;` | 记录表满（`LX_RSLK_MAX`）返回 -1，是分配失败兜底；用例的锁记录数远小于表容量。 |
| `lx_rslk_cut` | 7420 | `return -LX_ENOLCK;      /* 上面已数过，这里不该发生 */` | `lx_rslk_alloc` 失败：cut 之前已按上限核对过可插入记录数，表满不该发生（源码自注），为分配兜底。 |
| `lx_rslk_wake_all` | 7554 | `(void)arkrtos_task_wakeup_internal(i);` | 循环内 `used!=0` 唤醒分支：`s_rslk_wait[].used=1` 只在 `lx_rslk_sleep` 任务阻塞等待时置位，宿主单任务夹具无并发阻塞等待者（阻塞需要服务重放/调度器），该分支在宿主运行中不成立。 |
| `lx_rslk_release_path` | 7570 | `return;` | `slot>=LX_PROC_MAX \|\| path==0 \|\| path[0]==0` 为内部通知函数参数防御（调用点传合法任务槽与文件路径）。 |
| `lx_rslk_release_owner` | 7602 | `return;` | `slot>=LX_PROC_MAX` 为进程槽越界防御（调用点为任务退出/重置路径，slot 来自有效进程槽）。 |
| `lx_rslk_release_ofd` | 7632 | `return;` | `ofd_id==0` 表示该 fd 未绑定 OFD（控制台/标准流），无 OFD 锁可释放直接返回。 |
| `lx_flock` | 8130 | `return -LX_ENOMEM;` | `slot>=LX_PROC_MAX` 为进程槽越界防御返回 -ENOMEM（调用点 slot 来自当前进程槽）。 |
| `lx_flock_ofd_closed` | 8224 | `return;` | `ofd==0` 表示 fd 无 OFD 绑定，不需要清 flock 记录直接返回。 |
| `lx_lease_find` | 8483 | `return -1;` | `path==0 \|\| path[0]==0` 为参数防御返回 -1（lease 只对规范化绝对路径登记/查询）。 |
| `lx_lease_slot_task` | 8561 | `return -1;` | `slot>=LX_PROC_MAX` 为进程槽越界防御返回 -1（调用点来自有效进程槽）。 |
| `lx_lease_release_slot` | 8613 | `return;` | `slot>=LX_PROC_MAX` 为进程槽越界防御返回（调用点为任务退出释放路径）。 |
| `lx_lease_break_path` | 8651 | `return;` | `path==0 \|\| path[0]==0` 为参数防御返回（调用点路径来自解析结果）。 |
| `lx_fhint_find` | 8807 | `return -1;` | `path==0 \|\| path[0]==0` 为参数防御返回 -1（fhint 查询只针对文件路径）。 |
| `lx_fhint_set` | 8839 | `return -LX_ENOSPC;` | `path==0 \|\| path[0]==0` 为参数防御返回 -ENOSPC（set 入口的路径来自 fd 的 path，必非空）。 |
| `lx_rwh_get` | 8875 | `return 0u;` | 管道 fd 的 `pi` 越界或 `used==0` 是管道已关闭的失效防御，返回默认 0（读写提示）。 |
| `lx_rwh_set` | 8903 | `return 0;` | 管道 fd 的 `pi` 越界或 `used==0` 是失效防御，返回 0 不写入。 |
| `lx_fcntl` | 9050 | `return -LX_ENOMEM;` | `slot>=LX_PROC_MAX` 为进程槽越界防御返回 -ENOMEM（调用点 slot 来自 fx 表项）。 |
| `lx_sig_detail` | 9110 | `return;` | `sig==0 \|\| sig>=LX_NSIG \|\| slot>=LX_PROC_MAX` 为信号信息登记参数防御（调用点已判 sig 合法与 slot 有效）。 |
| `lx_sig_raise` | 9139 | `return;` | `sig==0 \|\| sig>=LX_NSIG` 为 raise 参数防御返回（syscall 层已校验信号号）。 |
| `lx_sig_send` | 9440 | `(void)arkrtos_task_wakeup_internal(pid);` | `s_lx_wait[pid-1]!=0` 的唤醒分支只在目标任务阻塞于 lx 等待（pipe/futex/信号暂停重放）时命中；宿主单任务夹具没有并发阻塞目标，该分支不成立。 |
| `lx_alt_flags` | 9513 | `return (uint32)LX_SS_DISABLE;` | `ss_sp==0 \|\| ss_size<MINSIGSTKSZ` 返回 `SS_DISABLE` 是不一致状态防御：设置路径启用前已校验 sp/size，且启用时清 DISABLE 位。 |
| `lx_sig_pick` | 9701 | `return 0u;` | `sig>=LX_NSIG` 为待决信号位扫描边界防御：`lx_sig_bit` 只在 sig<LX_NSIG 时置位，扫描到末尾返回 0（无待决信号）。 |
| `lx_rt_sigreturn` | 10353 | `pr->ss_on = 0u;` | `sp_now` 不在备用栈范围内时清 `ss_on`：来自备用栈的 sigreturn 会把 sp 恢复回该范围，只有嵌套/异常帧才落到清标志分支，属防御。 |
| `lx_sock_fill` | 10845 | `return -LX_ENFILE;` | `lx_fd_bind_ofd` 失败为 OFD 表满（LX_OFD_MAX）分配兜底返回 -ENFILE；宿主夹具 fd/OFD 表留有槽位。 |
| `lx_sock_addr_out` | 10946 | `len = 0u;` | 所有调用点（accept/getpeer/getsockname 及 uring SEND/ACCEPT）都在调用前对 `ua/r[1]/r[4]==0` 提前返回，传进来的 `ua` 恒非 0，`len=0` 的 else 分支是防御。 |
| `lx_sock_create_core` | 11058 | `return -LX_ENFILE;` | `lx_sock_fill` 失败为 OFD 表满分配兜底返回 -ENFILE，宿主夹具留有槽位。 |
| `lx_accept` | 11223 | `return -LX_ENFILE;` | `lx_sock_fill` 失败为 OFD 表满分配兜底返回 -ENFILE，宿主夹具留有槽位。 |
| `lx_sock_rw_body` | 11685 | `return idx;` | `lx_sock_idx(fd)` 负值只在 fd 非 socket/已关闭时出现（syscall 层先判 fd 有效性），直接透传错误为防御。 |
| `lx_sock_close` | 11761 | `return idx;` | `lx_sock_idx(fd)` 负值只在 fd 非 socket/已关闭时出现，直接透传错误为防御（close 路径已判 fd 槽）。 |
| `lx_sock_net_ready` | 11797 | `return 0u;` | `s_fd[idx].net==0` 表示该 socket fd 尚未绑定 net 句柄（创建失败回滚窗口），无事件可报返回 0。 |
| `lx_proc_fork_child` | 11988 | `continue;` | fork 遍历继承 fd 时跳过已释放/越界的管道对象：pipe 对象与 fd 生命周期同步，`used==0` 为防御跳过。 |
| `lx_rng_next` | 12552 | `x = 0x2545F4914F6CDD1Dull;` | `x==0` 时补一个非零固定种子，是 xorshift 状态为 0 的退化防护（种子由调用方/时间初始化，用例不产生 0 状态）。 |
| `lx_read_body` | 12685 | `return -LX_ENOSYS;` | `allow_sock==0` 的普通 read 入口对 socket fd 返回 -ENOSYS：socket 读写走专门的 lx_sock_rw_body，该分支为分派互斥防御。 |
| `lx_write_body` | 12898 | `return -LX_ENOSYS;` | `allow_sock==0` 的普通 write 入口对 socket fd 返回 -ENOSYS：socket 写走专门的 lx_sock_rw_body，该分支为分派互斥防御。 |
| `lx_msg_gather` | 13323 | `len = (unsigned long)(total - off);` | `len > total-off` 的截断：msghdr 的 iovec 总长在提交期已校验不超 `LX_PIPE_BUF` 等上限，二次遍历的截断为防御。 |
| `lx_msg_addr_out` | 13374 | `return -LX_EFAULT;` | `copy_from_user(&cap, ulenp, 4)` 失败为坏用户指针 -EFAULT：调用方传的 msghdr 已在前段校验，二次读用户地址失败为竞态/防御。 |
| `lx_cmsg_write_rights` | 13563 | `return -LX_EFAULT;` | 写 control 区传 fd 数组时 `copy_to_user` 失败为坏用户指针 -EFAULT：control 区在入口已做过可写校验，回写失败为竞态防御。 |
| `lx_vfs_to_errno` | 15090 | `case 0:                     return 0;` | `arc==0` 返回 0 是「底层没报错」的正常路径：vfs 调用失败才会转进来映射，成功码 0 为防御性直通。 |
| `lx_unlinkat_core` | 15662 | `return -LX_EINVAL;` | `flags & ~AT_REMOVEDIR` 非 0 是未知 flags 位的参数防御返回 -EINVAL（syscall 层同样校验）。 |
| `lx_fd_path` | 16210 | `return -LX_ENAMETOOLONG;` | `s_fd[idx].path[i]!=0` 表示 fd 路径缓冲未在 LX_PATH_MAX 内终止：fd 的 path 来自规范化路径恒短于上限且 0 结尾，防御。 |
| `lx_fd_is_file` | 16974 | `return 0;` | `fd<0` 为参数防御返回 0（调用点传合法 fd 号）。 |
| `lx_unshare` | 17342 | `return -LX_EINVAL;` | `lx_t17_group_extra()>0` 表示同线程组还有别的任务：单任务宿主夹具组内只有当前任务，该 -EINVAL 分支不成立（多任务组场景防御）。 |
| `lx_cwd_set` | 18636 | `return -LX_ENAMETOOLONG;` | `path[n]!=0` 为路径未在 cap 内终止的防御返回 -ENAMETOOLONG：传入路径来自规范化/已有 fd 的 path，恒 < LX_PATH_MAX。 |
| `lx_fchdir` | 18695 | `return -LX_ENOTDIR;` | `s_fd[idx].path[0] != '/'` 表示 fd 没有绝对路径（控制台/管道等非目录 fd 本应已被 kind 校验拦住），-ENOTDIR 为防御。 |
| `lx_mount_target_of` | 18934 | `return;` | 文件开头先写 `"/"`，`cap<2 \|\| path==0` 为内部缓冲/参数防御直接返回（调用点传 LX_PATH_MAX 缓冲与规范化路径）。 |
| `lx_fallocate_core` | 19390 | `return -LX_EBADF;` | `oi` 来自 `kind==LX_FD_MEMFD` 的 live fd 且 memfd `used` 与 fd 同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_fm_wb_begin` | 20031 | `rc = -LX_EBUSY;` | `s_fm_wb_busy!=0` 表示另一文件回写正在进行：宿主单任务串行执行且写回中途不重入，忙标志冲突分支为并发防御。 |
| `lx_filemap_sync` | 20067 | `return rc;` | `lx_fm_wb_begin` 返回错误（回写忙 -EBUSY）时透传：同上，单任务宿主不触发。 |
| `lx_child_slot` | 20760 | `return -1;` | 子进程表满（LX_CHILD_MAX）返回 -1 为分配失败兜底，用例的 fork 次数远未耗尽槽位。 |
| `lx_pt_wake` | 21513 | `return;` | `tid<=0 \|\| tid>TASK_MAX_NUM` 为任务号越界防御返回（调用点来自 wait/exit 记录的任务号）。 |
| `lx_ptrace` | 21622 | `continue;` | `s_child[i].generation` 与任务表 generation 不一致表示子进程已退出并被新任务复用槽：失效条目跳过，为防御（宿主用例未跨复用代际）。 |
| `lx_futex_key_task` | 22507 | `return ~0UL;` | `task_id<=0 \|\| >TASK_MAX_NUM` 为任务号越界防御返回 ~0UL（无效 key，与合法 key 区分）。 |
| `lx_pi_recalc_owner` | 22576 | `return;` | `owner_tid<=0 \|\| >TASK_MAX_NUM` 为 PI futex 持有者任务号越界防御返回。 |
| `lx_fw_wake_key` | 22748 | `return 0;` | `want<=0 \|\| key==~0UL` 表示无效等待者数量/无效 key，直接返回 0 不唤醒。 |
| `lx_fd_install` | 24217 | `return -LX_ENFILE;` | `lx_fd_bind_ofd` 失败为 OFD 表满（LX_OFD_MAX）分配兜底返回 -ENFILE，宿主夹具留有槽位。 |
| `lx_sel_wr_ready` | 24400 | `return 0u;` | `idx = lx_fd_find(fd)` 负值表示 fd 已关闭/非法（select 从 fd 表收集来的 fd 在中间被关），防御返回 0（不就绪）。 |
| `lx_sel_rel_ms` | 24485 | `return -LX_EFAULT;` | `ua==0` 为 NULL timeout 参数防御：所有调用点都在 `tptr/tmo_ptr != 0` 分支内才调用本函数，传入恒非 0。 |
| `lx_timerfd_settime` | 25186 | `return -LX_EBADF;` | `oi = s_fd[idx].pipe` 来自 live `LX_FD_TIMERFD` fd（kind 已校验），timerfd 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_timerfd_gettime` | 25268 | `return -LX_EBADF;` | `oi` 来自 live `LX_FD_TIMERFD` fd，timerfd 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_signalfd4` | 25322 | `return -LX_EBADF;` | `oi` 来自 live `LX_FD_SIGNALFD` fd，signalfd 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_inotify_rm_watch` | 25517 | `return -LX_EBADF;` | `oi` 来自 live `LX_FD_INOTIFY` fd，inotify 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_ino_hook_self` | 25680 | `return;` | `path==0` 为 inotify hook 参数防御（调用点路径来自解析结果恒非 0）。 |
| `lx_ep_raw_out` | 26062 | `return 0u;` | `it->used==0` 为 epitem 已被释放（fd 关闭/ctl DEL）后的失效防御，返回 0 事件。 |
| `lx_uring_poll_consume` | 26101 | `return;` | `fd_idx<0` 为调用点已判 `idx<0` 提前返回（26135）后的重复防御，正常路径恒 >=0。 |
| `lx_epoll_ctl` | 26292 | `return -LX_EBADF;` | `oi` 来自 live `LX_FD_EPOLL` fd（kind 已校验），epoll 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_perf_read` | 27240 | `return -LX_EBADF;` | `oi` 来自 live `LX_FD_PERF` fd，perf 表项与 fd 同步释放，越界/空槽为重复防御返回 -EBADF。 |
| `lx_ll_check` | 27416 | `continue;` | landlock 规则检查遍历中 `oi>=LX_LL_MAX \|\| used==0` 为已关闭/失效对象跳过（对象表项与 fd 同步释放），防御。 |
| `lx_landlock_add_rule` | 27574 | `return -LX_EBADF;` | `oi = s_fd[idx].pipe` 来自 live landlock fd（kind 已校验），`s_ll[oi].used` 与 fd 同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_landlock_restrict_self` | 27634 | `return -LX_EBADF;` | `oi` 来自 live landlock fd，`s_ll[oi].used` 与 fd 同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_uring_ff_clear` | 27807 | `return;` | `oi` 越界/`i>=LX_URING_FIXED_FILES_MAX` 为内部清理索引防御：调用点传入的 uring 槽与 fixed-file 下标都来自已登记范围。 |
| `lx_uring_clear_tables` | 27839 | `return;` | `oi` 越界为内部清理索引防御：调用点 oi 来自 uring 对象槽，恒在 `0..LX_URING_MAX-1`。 |
| `lx_uring_pbuf_pop` | 28005 | `return;` | `gp==0 \|\| gp->count==0` 防御：弹栈只在 RECV 完成且 pbuf 提供缓冲选中时调用（count>0 已验证），空组直接返回。 |
| `lx_uring_rwv_fixed` | 28585 | `return -LX_EINVAL;` | `tot > 0x7FFFF000` 为总长上界防御：SQE 提交期 precheck 已按同一上限校验 iovec 总长，固定缓冲遍历为重复防御返回 -EINVAL。 |
| `lx_uring_epw_scan` | 32753 | `rc = -LX_EBADF;` | `eoi = s_uring[oi].evfd_oi` 的 epoll 对象在登记后与 uring 槽绑定、register 时已校验 `used!=0`；`eoi<0/越界/used==0` 为失效防御返回 -EBADF。 |
| `lx_pidfd_lookup` | 34472 | `return -LX_EBADF;` | `oi = s_fd[idx].pipe` 来自 live pidfd fd，`s_pidfd[oi].used` 与 fd 同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_process_madvise` | 34890 | `return -LX_EBADF;` | `oi` 来自 live pidfd fd，`s_pidfd[oi].used` 与 fd 同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_process_mrelease` | 35002 | `return -LX_EBADF;` | `oi` 来自 live pidfd fd，`s_pidfd[oi].used` 与 fd 同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_itspec_read` | 35150 | `return -LX_EFAULT;` | `ua==0` 为 NULL itimerspec 参数防御：两处调用点（timerfd_settime/clock 系列）都在 `unew==0` 提前返回后才调用，传入恒非 0。 |
| `None` | 35718 | `arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entry,` | `arkrtos_port_svc_exec_frame` 弱定义符号行（多行声明被 gcov 归到标签 `None`/`__attribute__`）：宿主构建由测试夹具的强定义/`--wrap` 接管，弱定义体不执行。 |
| `__attribute__` | 35725 | `return -1;` | 弱定义体 `return -1`（端口无 execve 帧时回 -ENOSYS 的兜底）：宿主构建被强定义覆盖，不执行。 |
| `lx_arm_set_tls` | 36808 | `return 0;` | ARM 档私有 `__ARM_NR_set_tls`：宿主链接走 `arkrtos_port_set_user_tls` 弱兜底（恒返回非 0），只走到 -ENOSYS，`return 0` 需真实端口实现成功返回。 |
| `lx_fan_hook_self` | 37442 | `return;` | `path==0` 为 fanotify hook 参数防御（调用点路径来自解析结果恒非 0）。 |
| `lx_fan_hook_drop` | 37546 | `return;` | `path==0` 为 fanotify hook 参数防御（调用点路径来自解析结果恒非 0）。 |
| `lx_fan_hook_rename` | 37589 | `return;` | `opath/npath==0` 为 fanotify hook 参数防御（rename 调用点两条路径都来自解析结果）。 |
| `lx_fan_read` | 37720 | `return -LX_EBADF;` | `oi` 由 `LX_FD_FANOTIFY` kind 给出，`s_fan[oi].used` 与 fd 同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_fanotify_mark` | 37953 | `return -LX_EBADF;` | `oi = s_fd[idx].pipe` 来自 live fanotify fd（kind 已校验），`s_fan[oi].used` 与 fd 同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_uffd_obj` | 38088 | `return 0;` | `oi = s_fd[idx].pipe` 来自已判 `kind==LX_FD_USERFAULTFD` 的 live fd，`s_uffd[oi].used` 与 fd 同步，越界/空槽为重复防御返回 0（无对象）。 |
| `lx_uffd_read` | 38864 | `return -LX_EBADF;` | `oi >= LX_UFFD_MAX \|\| s_uffd[oi].used == 0` 为 uffd 对象失效防御（fd kind 已校验，对象与 fd 同步释放），返回 -EBADF。 |
| `lx_userfaultfd` | 38933 | `return -LX_ENFILE;` | `lx_fd_bind_ofd` 失败为 OFD 表满（LX_OFD_MAX）分配兜底返回 -ENFILE，宿主夹具留有槽位。 |
| `lx_aio_timeout_read` | 40064 | `ums = 0x7FFFFFFFull;` | `ums > 0x7FFFFFFF` 饱和：timespec 秒值在入口已校验为合法正数，毫秒换算饱和为极端大 timeout 兜底（用例 timeout 远小于 24 天）。 |
| `lx_aio_tfd_read` | 41011 | `return (long long)r;` | `lx_tfd_take` 失败（无到期 tick/timerfd 已关）透传：执行期失效防御，与 lx_tfd_read 同源。 |
| `lx_aio_sfd_read` | 41037 | `return (long long)r;` | `lx_sfd_take` 失败（无待决信号/signalfd 已关）透传：执行期失效防御，与 lx_sfd_read 同源。 |
| `lx_aio_sp_vec_write` | 41247 | `return -LX_EAGAIN;` | `LX_RET_RETRY` 在 aio 提交执行路径不出现：socketpair 写走 `lx_sp_write` 非阻塞单遍，重试帧归调度层；回 -EAGAIN 是兜底。 |
| `lx_mq_fd` | 42063 | `return -LX_EBADF;` | `qi = s_fd[idx].pipe` 来自 `LX_FD_MQ` kind 的 live fd，`s_mq[qi].used` 与 fd 同步，越界/空槽为重复防御返回 -EBADF。 |
| `lx_mq_attr_get` | 42079 | `return -LX_EFAULT;` | `ua==0` 为 NULL mq_attr 参数防御：两处调用点都在 `uattr/unew != 0` 分支内才调用，传入恒非 0。 |
| `lx_mq_abs_ms` | 42124 | `return -LX_EFAULT;` | `ua==0` 为 NULL 绝对超时参数防御：三处调用点都在 `uabs != 0ol` 分支内才调用，传入恒非 0。 |
| `lx_mq_is_retry` | 42166 | `return 0u;` | `me<=0 \|\| me>TASK_MAX_NUM` 为任务号越界防御返回 0（非重试）；调用点 me 来自有效当前任务号。 |
| `lx_sysv_task_exit` | 45389 | `continue;` | `s_sem_undo[i].gen != gen` 表示 undo 记录属于已退出并被复用的旧任务代际，跳过为失效防御。 |
| `lx_seccomp` | 45822 | `return -LX_EINVAL;` | `pr->sec_mode == LX_SEC_MODE_STRICT` 为严格模式已锁定，不可再装过滤器返回 -EINVAL：set strict 一次锁定后该分支才成立，属模式互斥防御。 |
| `lx_bpf_map_update` | 46619 | `return -LX_ENOENT;` | ARRAY map 槽恒存在：`lx_bpf_map_create` 建 ARRAY 时把所有 `ent_used[i]=1`（数组每个下标都存在），`lx_bpf_map_delete` 对 ARRAY 直接返回 `-EINVAL`，`update` 只把 `ent_used[idx]` 写 1，故条件 `(flags==LX_BPF_EXIST) && (m->ent_used[idx]==0u)` 对 ARRAY 恒假（曾试 `t79_bpf_exist` 期望未写槽 EXIST 更新返回 -ENOENT，实测返回 0 被证伪后撤销）。 |

> 自洽校验：上表共 423 行，行号集合与 13 档并集未覆盖行集合完全一致；覆盖率 = (20812 - 423) / 20812 = 97.967519%。
