# T53：io_uring_setup 参数与标志 / io_uring_enter 判序与等待 / ENABLE_RINGS / NO_SQARRAY（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T19/T52 把 `io_uring_setup`/`io_uring_enter`/`io_uring_register` 做成同步内联完成的最小环，
但 `io_uring_setup` 把 `flags` 一律判 `-EINVAL`、params 只回填 112 字节且不校验 `resv`/不回显
`flags`/不支持 `CQSIZE`/`CLAMP`/`R_DISABLED`/`NO_SQARRAY` 等位；`io_uring_enter` 对
`to_submit > entries`、`min_complete > cq_entries` 误回 `-EINVAL`，不接受 `0x20/0x40/0x80`
保留位，不解析第 5/6 参（`EXT_ARG`/直接 sigset/`timespec`），`GETEVENTS` 从不等待；
`io_uring_register` 缺 `ENABLE_RINGS(12)`；SQ 提交只走 array 间接、不支持 `NO_SQARRAY`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t53_probe.c`～`t53_probe6.c`
实测，把这一层语义补齐：`setup` 按 120 字节 `struct io_uring_params` 先拷入再校验
（`resv` 非零 `-EINVAL`、flags 已知/支持位拆分、`TASKRUN_FLAG` 需 `COOP_TASKRUN`、
`DEFER_TASKRUN` 需 `SINGLE_ISSUER`、`CQSIZE` 取整/上限、`CLAMP`、`R_DISABLED`、`NO_SQARRAY`）、
回显 `params.flags` 并回填 120 字节；`enter` 按实测判序（不再对 `to_submit`/`min_complete`
回 `-EINVAL`、`0x20/0x40/0x80` 接受并忽略、`0x100+` `-EINVAL`、`REGISTERED_RING` `-EBADF`、
`R_DISABLED` 环 `-EBADFD`）、`GETEVENTS` 真等待（直接 sigset / `EXT_ARG` 24 字节
`io_uring_getevents_arg` + `timespec` 超时 + 临时信号掩码，沿用 T50/T51 的
per-task 等待槽 + 100 ms 时间片 + `LX_RET_RETRY` 重放范式，无重放端口 `-EAGAIN`）；
`NO_SQARRAY` 下 SQE 直接按 `pos & sq_mask` 索引；`register` 新增 `ENABLE_RINGS(12)`。
其余已知位（`IOPOLL`/`SQPOLL`/`SQ_AFF`/`ATTACH_WQ`/`SQE128`/`CQE32`/`NO_MMAP`/
`REGISTERED_FD_ONLY`）本层如实 `-EINVAL`（边界见 §1.2）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（探针 `t53_probe.c`～`t53_probe6.c`，LP64，用户 `xw`；
`sizeof(struct io_uring_params)=120`、`flags@8`、`resv@28[3]`、`cq_entries@4`、
`sizeof(struct io_uring_getevents_arg)=24`（`{u64 sigmask; u32 sigmask_sz; u32 pad; u64 ts}`）、
`timespec` 16 字节）：

| 用例 | WSL 6.18 实测 | 本层现状（T19/T52） | 本批判定 |
|------|---------------|--------------------|---------|
| setup entries=0 | `-EINVAL`(22) | `-EINVAL` | **同** |
| setup entries=1/3/7/64 | sq 1/4/8/64，cq 2/8/16/128 | 同 | **同** |
| setup entries=65 / 32768 / 32769 / 65535 / 65536 / 0x80000001 | 65→128/256、32768→32768/65536，其余 `-EINVAL` | 本层上限 64（见边界） | **本层上限 64，超限无 CLAMP `-EINVAL`** |
| setup entries>64 带 `CLAMP` + 0x7fffffff | sq=32768,cq=65536 | 无 | **本层 CLAMP 夹到 64（边界）** |
| setup(0,NULL) / setup(0,坏指针) | `-EFAULT`(14)（params 先拷） | NULL `-EFAULT`，不先拷 | **同（改为先拷 120 字节）** |
| params.resv[0]/resv[2] 非 0 | `-EINVAL` | 不校验 | **做成真校验** |
| 无 `CQSIZE` 时 `params.cq_entries=999` | 被忽略（cq=2*sq） | 同 | **同** |
| setup flags=IOPOLL(0x1) / SQPOLL(0x2) / SQ_AFF(0x4) 单独 | IOPOLL/SQPOLL ok；SQ_AFF 单独 `-EINVAL`；SQ_AFF\|SQPOLL ok | 一律 `-EINVAL` | **拒绝 `-EINVAL`（边界）** |
| `CQSIZE(0x8)` cq=0 | `-EINVAL` | 无 | **做成真校验** |
| `CLAMP(0x10)` | ok | 无 | **做成真实现（本层上限 64）** |
| `ATTACH_WQ(0x20)` wq_fd=0 / 999 / 合法 uring fd | EINVAL / `-ENXIO`(6) / 新 fd ok | 无 | **拒绝 `-EINVAL`（边界）** |
| `R_DISABLED(0x40)` / `SUBMIT_ALL(0x80)` | ok | 无 | **做成真实现** |
| `COOP_TASKRUN(0x100)` | ok | 无 | **接受（记录）、行为不变** |
| `TASKRUN_FLAG(0x200)` 单独 / 与 COOP 组合 | `-EINVAL` / ok | 无 | **做成真校验（组合约束）** |
| `SQE128(0x400)` / `CQE32(0x800)` | ok | 无 | **拒绝 `-EINVAL`（边界）** |
| `SINGLE_ISSUER(0x1000)` | ok | 无 | **接受（记录）** |
| `DEFER_TASKRUN(0x2000)` 单独 / 与 COOP 组合 / 与 SINGLE 组合 | EINVAL / EINVAL / ok | 无 | **做成真校验（需 SINGLE_ISSUER）** |
| `NO_MMAP(0x4000)` | `-EFAULT`(14) | 无 | **拒绝 `-EINVAL`（边界）** |
| `REGISTERED_FD_ONLY(0x8000)` / 未知位 0x20000、0x100000 等 | `-EINVAL` | 无 | **拒绝 `-EINVAL`** |
| `NO_SQARRAY(0x10000)` | ok；SQE 直接按 `pos & sq_mask` 索引 | 无 | **做成真实现** |
| CQSIZE sq=4 cq=0/1/2 | `-EINVAL` | 无 | **做成真校验** |
| CQSIZE sq=4 cq=3/4/5/100 | 4/4/8/128（上取到 2 的幂） | 无 | **做成真实现** |
| CQSIZE cq=32768/65536 vs 65537/131072 | 32768/65536 成功；65537/131072 `-EINVAL`；带 CLAMP >65536 → 65536 | 无 | **本层上限 256，超限无 CLAMP `-EINVAL`、带 CLAMP 夹到 256（边界）** |
| setup 回显 `p.flags` | = 输入 flags | 不回显（只写到 104） | **回显并回填 120 字节** |
| `R_DISABLED` 环 `enter` | `-EBADFD`(77) | 无 | **做成真实现** |
| `register(12 ENABLE_RINGS, NULL, 0)` | 0；之后 enter 0；第二次 → `-EBADFD`；普通 ring → `-EBADFD`；arg!=NULL/nr=1 → `-EINVAL`（先校验参数） | register 12 `-EINVAL` | **做成真实现** |
| enter flags 0x20/0x40/0x80 | 0（接受并忽略） | `-EINVAL` | **接受并忽略** |
| enter flags 0x100 及以上 | `-EINVAL` | `-EINVAL` | **同** |
| enter `SQ_WAKEUP(0x2)`/`SQ_WAIT(0x4)` 非 SQPOLL | 0（不报 EINVAL） | 同 | **同** |
| enter `REGISTERED_RING(0x10)` | `-EBADF`(9) | `-EINVAL` | **做成 `-EBADF`** |
| enter `to_submit=9`(entries=8) / `0xffffffff` | 0（不校验上限） | `-EINVAL` | **订正：不校验上限，按可用 SQE 提交** |
| enter `min_complete=17 > cq_entries`（flags=0） | 0 | `-EINVAL` | **订正：不校验上限** |
| enter `min_complete=1` 无 GETEVENTS | 0 | 不等待 | **同** |
| GETEVENTS `min_complete=0` | 立即返回 0，不校验 sig/EXT_ARG 内容 | 不等待 | **同（参数也不解析）** |
| GETEVENTS `min=1` CQ 已就绪 + 直接 sig `sz=4`/坏指针 | 0（不校验 sig） | 不等待 | **同（就绪时不校验 sig）** |
| GETEVENTS `min=1` CQ 已就绪 + `EXT_ARG argsz!=24` | `-EINVAL`（即使就绪） | 无 | **做成真校验** |
| GETEVENTS `min=1` CQ 已就绪 + `EXT_ARG argp=NULL`/坏指针 | `-EFAULT`(14) | 无 | **做成真校验** |
| GETEVENTS `min=1` CQ 就绪 + `EXT_ARG sigmask_sz=4`/坏指针 | 0（不校验 sigmask） | 无 | **同** |
| GETEVENTS `min=1` CQ 就绪 + `EXT_ARG ts=坏指针` | `-EFAULT`（即使就绪也拷 ts） | 无 | **做成真校验** |
| GETEVENTS `min=1` CQ 就绪 + `EXT_ARG pad=8/32` | 0（pad 忽略） | 无 | **同** |
| GETEVENTS `EXT_ARG` 无 GETEVENTS（flags=0x8） | 0（不处理） | `-EINVAL` | **订正：无 GETEVENTS 不解析** |
| 需等待时直接 sig：`sig=NULL` 任意 sz | 等待（被信号打断 `-EINTR`） | 不等待 | **做成真实现** |
| 需等待时直接 sig：`sig!=NULL` 且 sz=0/4/128 | `-EINVAL` | — | **做成真校验** |
| 需等待时直接 sig：`sig=0x1234` 坏指针（sz=8） | `-EFAULT` | — | **做成真校验** |
| 需等待时 `EXT_ARG`：`argsz` 0/8/16/32 | `-EINVAL` | — | **做成真校验** |
| 需等待时 `EXT_ARG`：`sigmask!=0` 且 `sigmask_sz!=8` | `-EINVAL` | — | **做成真校验** |
| 需等待时 `EXT_ARG`：`sigmask!=0` 坏指针 | `-EFAULT` | — | **做成真校验** |
| 需等待时 `EXT_ARG`：`sigmask==0` 时 `sigmask_sz` 任意 | 不校验，等待 | — | **同** |
| 需等待时 `EXT_ARG`：`ts={0,0}` | 立即 `-ETIME`(62) | — | **做成真实现** |
| 需等待时 `EXT_ARG`：`ts=300ms` | 300 ms 后 `-ETIME` | — | **做成真实现** |
| 等待中 sigmask 屏蔽 SIGALRM 且 `ts` 到期 | 等到 `ts` 到期回 `-ETIME`（不被 SIGALRM 打断） | — | **做成真实现** |
| 等待中 sigmask 不屏蔽 SIGALRM、无 ts | 被 SIGALRM 打断 `-EINTR`(4) | — | **做成真实现** |
| 等待期间掩码 | 临时 sigmask 替换当前掩码，返回时恢复 | — | **做成真实现（复用 `lx_ss_arm/restore`）** |
| 等待成功/提交返回值 | 返回提交数（不是完成数） | 同 | **同** |
| NO_SQARRAY：写 sqe[0]、tail+1、enter(1) | 提交 1，CQE res=0 ud 正确 | 只走 array | **做成真实现** |

设计要点：
- **常量**：新增 `LX_EBADFD(77)`、`LX_ETIME(62)`、`LX_URING_CQ_ENTRIES_MAX(256u)`、
  `LX_URING_GETEVENTS_ARG_BYTES(24u)`；setup flags 全位：`IOPOLL 0x1`、`SQPOLL 0x2`、
  `SQ_AFF 0x4`、`CQSIZE 0x8`、`CLAMP 0x10`、`ATTACH_WQ 0x20`、`R_DISABLED 0x40`、
  `SUBMIT_ALL 0x80`、`COOP_TASKRUN 0x100`、`TASKRUN_FLAG 0x200`、`SQE128 0x400`、
  `CQE32 0x800`、`SINGLE_ISSUER 0x1000`、`DEFER_TASKRUN 0x2000`、`NO_MMAP 0x4000`、
  `REGISTERED_FD_ONLY 0x8000`、`NO_SQARRAY 0x10000`、`KNOWN=0x1FFFF`；
  `SUPPORTED = CQSIZE|CLAMP|R_DISABLED|SUBMIT_ALL|COOP_TASKRUN|TASKRUN_FLAG|SINGLE_ISSUER|DEFER_TASKRUN|NO_SQARRAY`。
  enter flags：`GETEVENTS 0x1`、`SQ_WAKEUP 0x2`、`SQ_WAIT 0x4`、`EXT_ARG 0x8`、
  `REGISTERED_RING 0x10`，允许掩码 `0x1F | 0xE0`（0x20/0x40/0x80 接受并忽略），其余 `-EINVAL`。
  register：`LX_URING_REG_ENABLE_RINGS(12u)`。
- **`lx_uring_t` 增字段**：`uint32 setup_flags; uint8 disabled;`（提交路径按 `NO_SQARRAY` 选索引用法）。
- **setup 判序**：`uparms==0 → -EFAULT`；先 `arkrtos_copy_from_user` 120 字节到内核缓冲
  （坏指针 `-EFAULT`，先于 entries/flags 校验）→ 读 `p_flags@8`、`p_cq@4`、`resv@28/32/36`：
  `(p_flags & ~KNOWN)!=0` 或 `(p_flags & ~SUPPORTED)!=0` 或 任一 resv 非 0 → `-EINVAL`；
  `TASKRUN_FLAG && !COOP_TASKRUN → -EINVAL`；`DEFER_TASKRUN && !SINGLE_ISSUER → -EINVAL`；
  `entries==0 → -EINVAL`；`entries>64`：有 `CLAMP` 夹到 64 否则 `-EINVAL`；上取 2 的幂 `ent`；
  `CQSIZE`：`cq0==0 → -EINVAL`；`cq0>256`：有 `CLAMP` 夹到 256 否则 `-EINVAL`；否则上取 2 的幂
  （防溢出：用 `while(t<cq0 && t<256) t<<=1` 判）后 `cq < ent → -EINVAL`；无 `CQSIZE` 时
  `cq=2*ent`。记录 `setup_flags=p_flags`、`disabled=(p_flags&R_DISABLED)?1:0`；分配槽、
  安装 fd；回填 120 字节 params：全零缓冲 + `sq_entries@0=ent`、`cq_entries@4=cq`、
  `flags@8=p_flags`（回显）、`features@20=0`、`sq_off@40..64` 与 `cq_off@80..104` 保持
  既有内部布局（用户按返回 offsets 使用）；`copy_to_user` 120 字节，失败归还槽与 fd 回 `-EFAULT`。
- **enter 判序**：`fd` 坏 `-EBADF`、非 uring `-EINVAL`；flags 不在允许掩码 → `-EINVAL`；
  `REGISTERED_RING → -EBADF`；`disabled → -EBADFD`。
  重放检测：同任务 `s_uring_wait[me-1].used` 且 `(fd,oi)` 匹配 → 走重放；不匹配则
  `lx_ss_restore/forget` 清旧登记按新调用处理（与 AIO 一致：陈旧登记先清）。
  首次进入：若 `GETEVENTS && EXT_ARG`：读 arg4 `argp`、arg5 `argsz`；`argsz!=24 → -EINVAL`；
  `copy_from_user` 24 字节（`argp==0`/坏指针 `-EFAULT`）；解析 `sigmask@0(u64)`、
  `sigmask_sz@8(u32)`、`pad@12` 忽略、`ts@16(u64)`；`ts!=0` 时记下并稍后在等待路径拷
  ——**但按实测：即使 CQ 就绪也先拷贝 ts**：`copy_from_user` 16 字节 `__kernel_timespec`
  （坏指针 `-EFAULT`），解析 `sec/nsec` 算 `ts_ms`（`ts!=0`）；`min_complete==0` 时不解析
  （按实测早返回）。`ext_ts_ms` 的换算：`sec<0` 或 `nsec<0` 或 `nsec>=1e9` 视为立即到期
  （边界 §1.2）；否则 `ms = ceil((sec*1000) + ceil(nsec/1e6))` 饱和到 `0x7FFFFFFF`。
  环未 mmap（sq/cq/sqe 任一 0）→ `-EFAULT`；`sq_tail < sq_head → -EINVAL`；
  `avail=sq_tail-sq_head`，`n = min(to_submit, avail)`（不再校验 `to_submit`/`min_complete` 上限）；
  逐条提交（`NO_SQARRAY` 时 `slot = pos & sq_mask`，否则读 array），写 CQE（保留 overflow++
  与 `lx_uring_notify`）；写 SQ head/cq tail；`submitted = n`。
  等待判定：仅当 `GETEVENTS && min_complete>0 && (cq_tail_local - cq_head) < min_complete`
  才进入等待路径，否则直接返回 `n`。
- **等待路径**（仿 T50/T51 AIO 范式）：per-task `lx_uring_wait_t s_uring_wait[ARKRTOS_TASK_MAX_NUM]`
  `{uint8 used; uint8 inf; int32 oi; int32 fd; uint32 nsubmit; uint32 min_complete; uint32 deadline_ms;}`
  首次进入时：
  1）直接 sig（非 EXT_ARG）：`argp!=0` 时 `argsz` 必须 ==8 否则 `-EINVAL`，`copy_from_user`
     8 字节（坏指针 `-EFAULT`）为临时掩码；`argp==0` 不设掩码；`argsz` 任意不校验。
  2）EXT_ARG：`sigmask!=0` 时 `sigmask_sz` 必须 ==8 否则 `-EINVAL`，`copy_from_user`
     8 字节（坏指针 `-EFAULT`）为临时掩码；`sigmask==0` 时不校验 `sigmask_sz`。
  3）若给了临时掩码且 me 有效：`lx_ss_arm(me, mask)`（`lx_ss_arm` 幂等，重放时不再覆盖）。
  4）CQ 重新读 `cq_head/cq_tail`：`ready >= min_complete` → `lx_uring_wait_end(me, nsubmit)`。
  5）`lx_sig_pending_unblocked()!=0` → `lx_uring_wait_end(me, -EINTR)`（检查 -EINTR 优先于
     `ts` 到期，与 T51 一致）。
  6）有 `ts` 且 `ts_ms==0`（含 `{0,0}`）或 `now >= dl` → `lx_uring_wait_end(me, -ETIME)`。
  7）无任务身份 `me_ok==0` → `lx_uring_wait_end(me, nsubmit)`（不阻塞）。
  8）`arkrtos_port_svc_restart(p_ctx)!=0` → `lx_uring_wait_end(me, -EAGAIN)`（不假装睡）。
  9）首次进且有限时：`dl = now + ts_ms`；`rem = min(LX_WAIT_SLICE_MS, dl-now)`（限时且不足
     100 ms 时取剩余，至少 1 ms；无限时为 100 ms）；临界区写 wait 槽；`arkrtos_task_block_in_critical(rem)`；
     返回 `LX_RET_RETRY`（armed 掩码跨时间片保持，不 restore）。
  重放进入：跳过参数解析/提交（`submitted` 用槽里的 `nsubmit`），重新读 CQ 判就绪、查 pending
  信号、查 deadline 到期，否则继续睡剩余时间片并 `LX_RET_RETRY`。
  统一收尾 `lx_uring_wait_end(me, rc)` = `lx_ss_restore(me)` + 清 wait 槽 + 返回 rc；
  `LX_RET_RETRY` 分支不调用它。
- **NO_SQARRAY**：`setup_flags & NO_SQARRAY` 时 SQE 槽号 = `pos & sq_mask`（不读 array，
  也不校验 array 槽）；否则沿用 array 间接。
- **register ENABLE_RINGS(12)**：先判 `nr!=0 || arg!=0 → -EINVAL`（参数校验先于状态）；
  再 `disabled==0 → -EBADFD`；否则 `disabled=0; return 0`。
- **生命周期**：`lx_uring_clear_tables` 或槽归零路径清与该 `oi` 相关的 `s_uring_wait` 登记
  （如有 armed 掩码已由 onwer 的返回路径恢复或在此 `lx_ss_restore`）；`arkrtos_linux_abi_reset`
  清 `s_uring_wait[i].used=0`（并 `lx_ss_forget` 对应任务号）。

### 1.2 诚实边界

1. 本层 `entries` 上限 64（Linux 32768）、`cq_entries` 上限 256（Linux 65536）；`CLAMP` 夹到
   本层上限而非 Linux 上限；`entries > 64` 或 `CQSIZE cq > 256` 且不带 `CLAMP` 时 `-EINVAL`
   （Linux 在这些区间可能成功）。
2. 已知但本层不实现的 setup flags 一律 `-EINVAL`：`IOPOLL(0x1)`、`SQPOLL(0x2)`、
   `SQ_AFF(0x4)`、`ATTACH_WQ(0x20)`、`SQE128(0x400)`、`CQE32(0x800)`、`NO_MMAP(0x4000)`、
   `REGISTERED_FD_ONLY(0x8000)`（WSL 实测其中若干可成功；本层没有轮询内核、没有 sqpoll
   线程、没有 128 字节 SQE/32 字节 CQE 布局、没有 wq 共享，不假装接受）。
3. `COOP_TASKRUN(0x100)`、`SUBMIT_ALL(0x80)`、`SINGLE_ISSUER(0x1000)` 接受并记录在
   `setup_flags`，但本层运行期是同步内联提交，没有 task work 队列/批量提交差异；TASKRUN_FLAG /
   DEFER_TASKRUN 只做组合约束校验。
4. `sq_off`/`cq_off` 仍按本层内部布局（与 Linux 6.18 的偏移不同），用户须按 `params` 返回的
   offsets 使用；`features=0`（不声明 SINGLE_MMAP 等特性）。
5. `EXT_ARG` 的 `ts` 换算按毫秒向上取整、饱和；`sec<0`/`nsec<0`/`nsec>=1e9` 视为立即到期
   `-ETIME`（未与 Linux 逐值核对，如实列为边界）；`pad` 任意值忽略。
6. 等待期间无「异步完成到达」通路：CQ 不会在等待中由其他任务新增 CQE（单任务阻塞模型），
   因此等待只可能被信号、`ts` 到期、或端口不支持重放打断；直接 sig / EXT_ARG 的临时掩码
   以 `lx_ss_arm` 替换当前掩码（丢 KILL/STOP），返回路径恢复；handler 执行期掩码差异同 T51。
7. 无重放能力的端口（`arkrtos_port_svc_restart` 失败）如实回 `-EAGAIN`，不假装睡到超时/被信号；
   宿主默认档具备重放能力（沿用 T50/T51 测试范式）。
8. `REGISTERED_RING` 无注册环形支持，恒 `-EBADF`；`io_uring_register` 其余未列 opcode 仍 `-EINVAL`；
   不声称 100% 语义兼容；本批只补这一层并保持八档可编。

## 2. 判据（正向 + 反假绿）

正向：
1. 八档（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）全部编译通过，无新增告警。
2. setup 判序与边界：`setup(0,NULL)`/坏指针 `-EFAULT`；`resv[0]/resv[2]` 非 0 `-EINVAL`；
   `entries=0` `-EINVAL`；`entries=64` 成功 sq=64/cq=128；`entries=65` 无 CLAMP `-EINVAL`；
   `entries=65|CLAMP` 成功 sq=64/cq=128；`entries=0x7fffffff|CLAMP` 成功（夹到 64）；
   无 CQSIZE 时 `cq_entries=999` 被忽略（回 `2*ent`）。
3. setup flags 接受面：`CQSIZE`、`CLAMP`、`R_DISABLED`、`SUBMIT_ALL`、`COOP_TASKRUN`、
   `COOP_TASKRUN|TASKRUN_FLAG`、`SINGLE_ISSUER`、`SINGLE_ISSUER|DEFER_TASKRUN`、`NO_SQARRAY`
   各自成功且 `params.flags` 回显等于输入；params 120 字节（尾部 resv 清零，`features=0`）。
   flags 拒绝面：`IOPOLL`/`SQPOLL`/`SQ_AFF`/`ATTACH_WQ`/`SQE128`/`CQE32`/`NO_MMAP`/
   `REGISTERED_FD_ONLY`/未知位 `0x20000`/`0x100000` 均 `-EINVAL`；`TASKRUN_FLAG` 单独 `-EINVAL`；
   `DEFER_TASKRUN` 单独或仅 `COOP_TASKRUN` 组合 `-EINVAL`。
4. CQSIZE 边界：sq=4 时 cq=0/1/2 `-EINVAL`；cq=3 → 4；cq=4 → 4；cq=5 → 8；cq=100 → 128；
   sq=5(→8) cq=7 → 8、cq=9 → 16；cq=300 无 CLAMP `-EINVAL`、带 CLAMP → 256。
5. `R_DISABLED` + `ENABLE_RINGS(12)`：disabled 环 enter `-EBADFD`；`register(12,NULL,0) → 0`；
   之后 enter `0`；第二次 ENABLE `-EBADFD`；普通 ring ENABLE `-EBADFD`；ENABLE `arg!=NULL,nr=1`
   `-EINVAL`（参数先于状态）。
6. enter flags：`0x20`/`0x40`/`0x80` 接受并忽略；`0x100` 及以上 `-EINVAL`；`SQ_WAKEUP`/`SQ_WAIT`
   非 SQPOLL 也返回 0；`REGISTERED_RING` `-EBADF`；`EXT_ARG` 无 `GETEVENTS` 不解析（返回 0）。
7. enter 提交判序：`to_submit=9`（entries=8，无 pending SQE）→ 0；`to_submit=0xffffffff` → 0；
   `min_complete=17 > cq_entries`（flags=0）→ 0；返回值为提交数。
8. GETEVENTS 快速路径：`min_complete=0` 立即返回且不校验 sig/EXT_ARG；CQ 已就绪时直接 sig
   坏指针/sz=4 不校验返回 0、EXT_ARG `sigmask_sz=4`/坏指针不校验返回 0；但 EXT_ARG `argsz!=24`
   即使就绪也 `-EINVAL`、`argp=NULL`/坏指针 `-EFAULT`、`ts` 坏指针即使就绪也 `-EFAULT`、`pad`
   任意值忽略。
9. 需要等待时（CQ 空、`min=1`）：直接 sig `sig=NULL` → 走等待（无重放端口 `-EAGAIN`）；
   `sig!=NULL` `sz=0/4/128` `-EINVAL`；坏指针 `-EFAULT`；EXT_ARG `argsz` 0/8/16/32 `-EINVAL`；
   `sigmask!=0` 且 `sigmask_sz!=8` `-EINVAL`、坏指针 `-EFAULT`；`sigmask==0` 时 `sigmask_sz`
   任意不校验；`ts={0,0}` 立即 `-ETIME`。
10. 重放路径（`ARKRTOS_HOST_NO_PORT_RESTART` 或宿主重放档）：`ts=300ms` 经多时间片后 `-ETIME`
    且耗时 ≥300 ms；`sigmask` 屏蔽 SIGALRM 时等到 `ts` 到期回 `-ETIME`；不屏蔽时被 SIGALRM
    打断 `-EINTR`；返回时掩码恢复为调用前原样；无 ts 无信号时按时间片 `LX_RET_RETRY` 登记 waiter
    并在信号打断后收尾。
11. `NO_SQARRAY`：setup flags=0x10000，写 sqe[0]（NOP, ud=0x1234）、tail=head+1、enter(1) → 1，
    CQ cqe0 res=0、ud=0x1234（不经过 array）。
12. 旧 T19 断言订正 2 处：`enter to_submit>entries` 由 `-EINVAL` 改为 0；`enter min_complete>cq_entries`
    （flags=0）由 `-EINVAL` 改为 0；T19 `flags=0x8`（EXT_ARG argsz=0 且无 GETEVENTS）改为 0
    （若旧断言为该组合）；T19/T52 其余用例保持全绿。
13. `linux_abi_gate.py` 14 passed/0 failed；`warn_gate.py` OK；`icount_stack_gate.py`
    10 passed/0 failed。

反假绿：
14. 不得把不支持的已知 setup flags 静默接受（必须 `-EINVAL` 并在边界列明）；不得对 `resv`
    非零/组合约束/TASKRUN_FLAG 单独放行。
15. 不得在 CQ 就绪时跳过 `EXT_ARG argsz`/`argp`/`ts` 校验换取假绿；不得在 `min_complete=0`
    时解析 sig/EXT_ARG。
16. 不得在无重放端口假装睡到超时/被信号打断返回 `-ETIME`/`-EINTR`（必须 `-EAGAIN`）；
    不得在等待返回路径漏 `lx_ss_restore` 导致掩码泄漏到下一次调用。
17. 不得把 `R_DISABLED` 环的 enter 判成功；不得让 ENABLE_RINGS 第二次成功或对普通 ring 成功；
    不得在 `arg!=NULL` 时先改状态。
18. 等待登记不得在 fd close/reset 后残留（reset 后重放不得复用旧槽）；`submitted` 返回提交数，
    不得返回完成数冒充。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：T53 实现。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t53` 用例与 main 接线（含旧断言订正）。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
