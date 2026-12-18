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

（待实现完成后回填）
