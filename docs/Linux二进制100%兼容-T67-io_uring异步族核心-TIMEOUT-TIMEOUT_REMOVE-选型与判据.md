# T67：io_uring 异步族核心：TIMEOUT / TIMEOUT_REMOVE（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T66 后本层 io_uring 已有 43 个同步 opcode（SELECT 档）/ 40 位（无 SELECT）与惰性扫描的 pending 表、追加 CQE 机制，
但异步族第二个核心 `TIMEOUT(11)`/`TIMEOUT_REMOVE(12)` 仍落 `res=-EINVAL`（probe 位为 0，T61 G 等断言把它写死为 0）。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t67_probe2.c`～`t67_probe5.c`
实测补齐 `TIMEOUT(11)`/`TIMEOUT_REMOVE(12)` 的受限真实现：复用 `lx_uring_t` 的 pending 表思路新增固定 16 槽 timeouts 表
（惰性扫描、无 hrtimer/中断），叠加 WSL 实测的 `timeout_flags@28` 掩码、`len@24==1` 严格闸门、prep 判序、
绝对/相对/多 shot 语义、`TIMEOUT_REMOVE` 双 CQE 取消与诚实边界。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`IORING_REGISTER_PROBE`
`struct io_uring_probe` 头部 16 字节 + 每项 8 字节，`nr_args=256`，`last=62 ops_len=63`，
opcode 11/12 的 supported 位均=1，op1..op60 全为 1）：

| 用例 | WSL 6.18 实测 | 本层现状（T66） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`TIMEOUT=11`、`TIMEOUT_REMOVE=12` | WSL 头文件枚举与 probe 均确认 op11/op12 supported=1 | `res=-EINVAL`、probe 位 0 | **做成受限真实现，八档全编入（不依赖 SELECT/SOCKET）：probe 非 SELECT 40→42 位、SELECT 43→45 位** |
| TIMEOUT 字段布局 | `addr@16`=`struct __kernel_timespec*`（16B：s64 sec + s64 nsec）；`len@24` 必须恰好 1；**timeout_flags 在 `rw_flags@28`**；`off@8` 完全忽略（任意值均接受）；`fd@4` 忽略（fd=999 仍正常计时）；`user_data@32` 照旧；`buf_index@40`/`file_index@44`/`personality@42`/`ioprio@2`/`addr3@48` 任一非 0 → `-EINVAL(22)` | `-EINVAL` | **同：timeout_flags 读 `f28`(rw_flags)，不读 off；len 必须 ==1；off/fd 忽略；buf_index/file_index/personality/ioprio/addr3 任一非 0 → `-EINVAL`** |
| TIMEOUT `len@24` 闸门 | `len=1` 正常；`len=0`/`2`/`3` → `-EINVAL(22)`（不是 count 语义） | 无 | **同：`len != 1` → `-EINVAL`；不做完成计数取消（TIMEOUT(长)+NOP 完成后超时仍 pending）** |
| TIMEOUT timespec 校验与判序 | `addr=0` / 坏指针 `0x1000` → `-EFAULT(14)`；`tv_sec<0` 或 `tv_nsec<0` → `-EINVAL(22)`；`tv_nsec=1e9` 被接受（返回 `-62`，不报 `-EINVAL`） | 无 | **同：prep 字段/len/flags 闸门 `-EINVAL` → addr 拷贝 `-EFAULT` → 负值 timespec `-EINVAL`；`tv_nsec>=1e9` 按 `(sec += nsec/1e9, nsec %= 1e9)` 归一化后计毫秒（不要求 nsec<1e9）** |
| TIMEOUT flags（`rw_flags@28`）合法位 | 单 bit 实测：`ABS=0x1` 接受、`UPDATE=0x2` → `-EINVAL`、`BOOTTIME=0x4` 接受、`REALTIME=0x8` 接受、`LINK_TIMEOUT_UPDATE=0x10` → `-EINVAL`、`ETIME_SUCCESS=0x20` 接受、`MULTISHOT=0x40` 接受、`>=0x80` 位（0x80/0x100/0x200/…/0x1000）→ `-EINVAL`；组合：`ABS\|BOOTTIME(0x5)` 接受、`ABS\|REALTIME(0x9)` 接受、`ABS\|ETIME_SUCCESS(0x21)` 接受、`MULTISHOT\|ETIME_SUCCESS(0x60)` 接受、`MULTISHOT\|ABS(0x41)` → `-EINVAL`、`UPDATE\|…`（0x3/0x12/0x22/0x27/0x7f）→ `-EINVAL` | 无 | **同：合法掩码 `0x6D`（ABS\|BOOTTIME\|REALTIME\|ETIME_SUCCESS\|MULTISHOT）之外位 `-EINVAL`；`MULTISHOT\|ABS` 组合 `-EINVAL`；`BOOTTIME\|REALTIME` 组合未单独实测，本层按互斥 `-EINVAL`（边界 7）** |
| TIMEOUT SQE flags | `IOSQE_FIXED_FILE(0x1)` 接受并忽略（正常计时）；`IOSQE_IO_LINK(0x4)` 接受（链语义忽略）；`flags=0x80` → `-EINVAL` | 既有顶层只放行 47/48 等 | **同：op11 放行 FIXED_FILE\|IO_LINK（语义忽略），未知位 `-EINVAL`** |
| TIMEOUT 时效行为 | `ts=0 len=1` → 立即单条 CQE `res=-62(-ETIME)`、`flags=0`；相对 60ms 提交后未到点无 CQE，120ms 后 `enter(0)` 扫描出 1 条 `res=-62 flags=0 ud`；`GETEVENTS(min=1)` 阻塞到约 60ms（实测 elapsed=60ms）返回该 CQE | 无 | **同：时间源 `arkrtos_kernel_get_time()`（uint32 ms）；相对 `deadline = now + rel_ms`（取整毫秒、cap 0x7FFFFFFF）；未到点登记常驻表返回 PENDING，`enter` 普通路径与 GETEVENTS 重放路径扫描到期写 CQE `res=-ETIME flags=0`；阻塞等待时间片按最早 deadline 收紧（min(100ms, deadline-now, 至少 1ms)）** |
| TIMEOUT ABS / BOOTTIME / REALTIME | `ABS(0x1)`：timespec 为单调绝对时刻，过去/0 → 立即 `-62`，now+100ms → 到期 `-62`；`BOOTTIME`/`REALTIME` 接受，时钟基准内核维护 | 无 | **同：ABS `deadline = (uint32)((uint64)sec*1000 + nsec/1e6)` 取低 32 位，wrap 安全比较 `(int32)(now - deadline) >= 0`；BOOTTIME/REALTIME 接受但本层无墙钟/启动时钟，按单调 tick 同口径处理（边界 3/8）** |
| ETIME_SUCCESS(0x20) | WSL 6.18 接受该位，但到期仍回 `res=-62 flags=0`（不是 0）；MULTI+ETS 亦 `-62 flags=0x2` | 无 | **同：接受该位并忽略（res 保持 `-ETIME`，不改成 0；记录边界 5）** |
| MULTISHOT(0x40) | 20ms 间隔：到期后周期性写 CQE `res=-62 flags=0x2(F_MORE)`（25ms 实测每 90ms 出多条）；`ts=0` 多 shot 一次 enter 内连发大量 CQE；`TIMEOUT_REMOVE` 取消后停止（主 0 + 目标 -125，之后无 CQE） | 无 | **同：多 shot 首次到期写 1 条 `res=-ETIME flags=0x2`；每次 enter 扫描至多写 1 条该条目 CQE（防 `ts=0` 死循环，边界 6）；条目常驻并置 `deadline = now + interval_ms`；取消后移除不再出 CQE** |
| TIMEOUT_REMOVE 字段与闸门 | `addr@16`=目标 `user_data`；`len@24` 必须 0（1/2 → `-EINVAL`）；`rw_flags@28` 必须 0（1/0x80 → `-EINVAL`）；`buf_index`/`file_index`/`personality`/`ioprio`/`addr3` 非 0 → `-EINVAL`；`off@8` 忽略；`fd@4` 忽略；SQE flags `0x80` → `-EINVAL`；`IOSQE_IO_LINK` 接受（查不到目标回 `-ENOENT`）；**`IOSQE_FIXED_FILE` → `-EINVAL`（与 TIMEOUT 不同）** | 无 | **同：prep 闸门按实测（`len!=0`、`f28!=0`、各字段非 0、SQE flags `0x80`、FIXED_FILE 均 `-EINVAL`）；IO_LINK 放行忽略；off/fd 忽略；查不到目标 `-ENOENT(-2)`** |
| TIMEOUT_REMOVE 取消语义 | 命中 pending：主 CQE `res=0 flags=0`（本条 ud），紧随追加 CQE `res=-125(-ECANCELED) flags=0`（目标 ud）；条目移除；再 REMOVE 同 ud → `-ENOENT`；已到期触发后再 REMOVE → `-ENOENT`；MULTI 目标同样 `0` + `-125` 且之后无 CQE | 无 | **同：`tmo[]` 按 `user_data == addr` 查表；命中清条目、设追加 CQE 字段（ud=目标 ud、res=`-LX_ECANCELED`、flags=0）返回 0；未命中 `-ENOENT`** |
| 编译告警/档位 | — | — | **八档全编入（不依赖 SELECT/SOCKET）：default/fork/sigio 三档 probe 40→42 位，socket/64/combo/sigio_socket/sigio_64 五档 43→45 位** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `TIMEOUT(11)`/`TIMEOUT_REMOVE(12)` 两个 opcode，八档全编入：非 SELECT 档（default/fork/sigio）probe 40→42 位、
   SELECT 档（socket/64/combo/sigio_socket/sigio_64）43→45 位；其余异步 opcode（`ASYNC_CANCEL(14)`/`LINK_TIMEOUT(15)`/`PROVIDE_BUFFERS(31)` 等）仍为 0。
2. **惰性扫描、无 hrtimer/中断/真异步唤醒**：到期只在 `lx_uring_enter` 入口（普通路径与 GETEVENTS 重放路径）扫描时判 `now >= deadline`；
   不注册内核定时器，不依赖中断主动置完成；进程不调用 enter 就不写 CQE（下次 enter 一次性补写）；`GETEVENTS` 阻塞等待沿用 T53 时间片，
   本批把等待片按最早 deadline 收紧为 `min(100ms, deadline-now, 至少 1ms)`，唤醒精度即毫秒级时间片，不是内核 hrtimer 精确唤醒。
3. 时间源是 `arkrtos_kernel_get_time()`（uint32 毫秒单调 tick）：相对超时按毫秒取整（`nsec/1e6` 截断、`tv_nsec>=1e9` 归一化）；
   绝对超时取 `(uint64)sec*1000+nsec/1e6` 的低 32 位，wrap 安全比较 `(int32)(now-deadline)>=0`；秒级时间戳超过约 49.7 天折返属已知边界。
   `BOOTTIME(0x4)`/`REALTIME(0x8)` 接受但本层无墙钟/启动时钟，按单调 tick 同口径处理（与真实 REALTIME 绝对时刻不同）。
4. `tv_nsec>=1e9` 被 WSL 接受（实测返回 `-62`）；本层按 `(sec += nsec/1e9, nsec %= 1e9)` 归一化后计毫秒，不要求 `nsec<1e9`；
   `tv_sec<0` 或 `tv_nsec<0` → `-EINVAL`。
5. `ETIME_SUCCESS(0x20)` 实测 WSL 6.18 到期仍回 `res=-62`（不是 0）；本层照实测：接受该位并忽略，res 保持 `-ETIME`、flags=0（MULTI 时 0x2）。
6. `MULTISHOT(0x40)` 接受；首次到期写 `res=-ETIME flags=0x2(F_MORE)`，之后每次扫描按 `interval_ms` 复报（`deadline = now + interval_ms`）；
   **每次 enter 扫描对同一 multi 条目至多写 1 条 CQE**（WSL `ts=0` 一次 enter 连发大量；本层限流防死循环，记为边界）；
   `MULTISHOT|ABS` 实测 `-EINVAL`，本层同；`MULTISHOT|ETIME_SUCCESS(0x60)` 接受（仍回 `-62 flags=0x2`）。
7. `UPDATE(0x2)`/`LINK_TIMEOUT_UPDATE(0x10)`/未知位 `>=0x80` 实测 `-EINVAL`，本层拒绝；`BOOTTIME|REALTIME(0xC)` 未单独实测，
   本层按互斥处理回 `-EINVAL`（不是 WSL 实测断言）。
8. `ABS(0x1)` 以本层单调毫秒 tick 为绝对时刻：过去/0 → 立即 `-ETIME`，未来 → 到期 `-ETIME`；本层无 REALTIME 墙钟同步。
9. `len@24` 必须恰好 == 1（严格）：`len=0/2/3` → `-EINVAL`；`len` 不是完成计数取消语义，`TIMEOUT(长)+NOP` 后超时仍 pending（实测确认）。
10. 判序：prep 字段/len/flags 非法 `-EINVAL` 先于一切；再 addr 拷贝（`addr==0` 或坏用户指针 `-EFAULT`）；再负值 timespec `-EINVAL`；
    `fd@4`/`off@8` 忽略；`buf_index`/`file_index`/`personality`/`ioprio`/`addr3` 任一非 0 → `-EINVAL`（实测）。
11. `lx_uring_t` 内 timeout 表定长 `LX_URING_TIMEOUT_MAX=16`（每环）；表满时新 TIMEOUT 回 `-ENOMEM(12)`（WSL 无此固定上限）；
    条目在 ring 关闭/reset 时随 `lx_uring_clear_tables` 清空；fork 不继承（对象类 fd 同既有口径）；
    `TIMEOUT_REMOVE` 命中回主 CQE `res=0` + 追加 CQE `res=-125`（目标 ud、flags=0，顺序主先追加后，走既有 CQ 满/溢出检查）。
12. 旧 `T54 E`/`T55 H`/`T56 H`/`T57 H`/`T58 J`/`T59 H`/`T61 G`/`T63 A`/`T64 A`/`T65 A`/`T66 A` 段 probe keep 集与
    `T61 G` 的 op11 断言（`probe op11(TIMEOUT) 仍为 0` → 起 T67 = 1 且新增 op12=1）在本批订正（全部八档加 11、12 位，计数 40/43→42/45）；
    不改系统调用号表、不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量 `ci_gate`/`coverage_gate`
    （留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t67` 经 `io_uring_setup`/`io_uring_enter` 入口断言，八档全编入）：
1. probe 与档位：八档 `REGISTER_PROBE` op11(TIMEOUT)=1、op12(TIMEOUT_REMOVE)=1；非 SELECT 档共 42 位为 1、SELECT 档共 45 位为 1；
   旧 `T54 E`/`T55 H`/`T56 H`/`T57 H`/`T58 J`/`T59 H`/`T61 G`/`T63 A`/`T64 A`/`T65 A`/`T66 A` keep 集与计数同步订正为 42/45，
   `T61 G` 的 op11 断言由 0 改 1 并加 op12=1。
2. TIMEOUT 立即到期面：`ts=0, len=1` 提交 → 单条 CQE `res==-62`、`flags==0`、user_data 一致；
   相对 60ms 提交后立即查 CQ 无 CQE（enter 返 1）；等待 ≥120ms 后 `enter(submit=0)` → 出 1 条 CQE `res==-62`、`flags==0`、ud 一致，且只出 1 条。
3. TIMEOUT GETEVENTS 阻塞面：提交相对 60ms 后 `enter(0, GETEVENTS, min_complete=1)` → 约 60ms 后返回（实测等待区间
   50ms～500ms，不得 0ms 提前/不挂死），写出 CQE `res==-62`、`flags==0`、ud 一致；等待槽清空、信号掩码恢复。
4. TIMEOUT prep 闸门与判序：`len=0/2/3` → `-EINVAL`；`buf_index=1`/`file_index=1`/`personality=1`/`ioprio!=0`/`addr3=1` → `-EINVAL`；
   以上均不得回 `-EFAULT`；`fd=999` 接受（忽略，正常计时）；`off=1` 接受（忽略，正常计时）。
5. TIMEOUT timespec 面：`addr=0` 或坏指针 `0x1000`（用户窗口内非法地址）→ `-EFAULT`（先于负值校验）；
   `tv_sec=-1` 或 `tv_nsec=-1`（合法 addr）→ `-EINVAL`；`tv_nsec=1e9` 接受（归一化为 1000ms 或到期 `-62`，不报 `-EINVAL`）。
6. TIMEOUT flags 面：合法位 `0x1`/`0x4`/`0x8`/`0x20`/`0x40` 与组合 `0x5`/`0x9`/`0x21`/`0x60` 接受；
   非法位 `0x2`/`0x10`/`0x80`/`0x100`/`0x3`/`0x12`/`0x22`/`0x27`/`0x7f`/`0x41` → `-EINVAL`；
   SQE flags `0x80` → `-EINVAL`；`IOSQE_FIXED_FILE`、`IOSQE_IO_LINK` 接受（语义忽略，正常计时）。
7. TIMEOUT ABS/时钟面：`ABS(0x1)` + 过去时刻（或 0）→ 立即 `-62`；`ABS` + now+100ms → 提交后无 CQE，等 ≥150ms 后 `enter(0)` → `-62`；
   `BOOTTIME`/`REALTIME` 接受并按单调 tick 计时（`ts=0` 立即 `-62`）。
8. MULTISHOT 面：`MULTISHOT(0x40)` + 相对 20ms → 提交后无 CQE；等 ≥30ms 后 `enter(0)` → 1 条 CQE `res==-62 flags==0x2(F_MORE)`；
   等 ≥30ms 再 `enter(0)` → 再出 1 条 `flags==0x2`；`TIMEOUT_REMOVE` 取消后出主 0 + 追加 -125 且之后不再出 CQE；
   `MULTISHOT` + `ts=0` 一次 `enter` 至多写 1 条 CQE（不刷爆 CQ / 不死循环）；`MULTISHOT|ETIME_SUCCESS(0x60)` 接受（出 `-62 flags=0x2`）。
9. ETIME_SUCCESS 面：`ETIME_SUCCESS(0x20)` + 相对 30ms → 到期 CQE 仍为 `res==-62 flags==0`（不是 0）；`ts=0` 立即 `-62`。
10. TIMEOUT_REMOVE 取消面：挂起 TIMEOUT（相对 5s，ud=0x7101）→ `TIMEOUT_REMOVE(addr=0x7101, len=0, 本条 ud=0x7102)` →
    两条 CQE：第 1 条 `res==0 flags==0 ud==0x7102`，第 2 条 `res==-125 flags==0 ud==0x7101`（顺序主先追加后）；
    再 `TIMEOUT_REMOVE(0x7101)` → `-ENOENT`；已触发（ts=0 立即完成）后再 REMOVE → `-ENOENT`；`TIMEOUT_REMOVE` 目标不存在 → `-ENOENT`。
11. TIMEOUT_REMOVE 闸门面：`len=1`/`len=2` → `-EINVAL`；`rw_flags=1`/`0x80` → `-EINVAL`；`buf_index=1`/`file_index=1`/`personality=1`/`ioprio!=0`/`addr3=1` → `-EINVAL`；
    SQE flags `0x80` → `-EINVAL`；**`IOSQE_FIXED_FILE` → `-EINVAL`**；`IOSQE_IO_LINK` 接受（查不到目标回 `-ENOENT`）；`off=1`/`fd=999` 忽略（查不到 → `-ENOENT`）；
    表满面：连续登记 16 条 pending TIMEOUT 成功，第 17 条回 `-ENOMEM(12)`；ring 释放/reset 后表清空（新环可再登记）；八档宿主（default/socket/64/combo/fork/sigio/sigio_socket/sigio_64）0 failed；
    `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
12. 不得假立即/假挂起：相对 60ms TIMEOUT 提交后不得立刻出 CQE（CQ 条数不变）；未到点前重复 `enter(0)` 不得凭空出 CQE；
    到点后 `enter(0)` 必须出真 `res==-62`；不得把未到期条目提前写出。
13. 不得把 `ts=0` 或 ABS 过去写成挂起：`ts=0 len=1` 必须当次 enter 即产生单条 CQE `res==-62 flags==0`；ABS 过去同理。
14. 不得跳 prep 或颠倒判序：坏字段/坏 len/坏 flags 必须 `-EINVAL`（不是 `-EFAULT`）；`addr=0` 或坏指针必须 `-EFAULT`（不是 `-EINVAL`）；
    负 timespec 必须 `-EINVAL`（不是 `-ETIME`）；`fd`/`off` 非 0 不得被拒。
15. 不得把 flags 读错位：timeout flags 必须读 `rw_flags@28`；`off=1`/`off=0x41` 等不得被当成 flags 而回 `-EINVAL`，`rw_flags=0x41` 必须 `-EINVAL`；
    不得把 `0x2`/`0x10`/`>=0x80` 当合法位放行。
16. 不得假取消/假成功：`TIMEOUT_REMOVE` 命中必须同时产出主 `res==0` 与原 ud `res==-125` 两条 CQE（顺序主先追加后，ud 正确），
    且之后条目不再产生任何 CQE；查不到必须 `-ENOENT`（不得静默回 0）；`FIXED_FILE` 在 TIMEOUT_REMOVE 上必须 `-EINVAL`（TIMEOUT 上必须接受）。
17. 不得假 MULTI：MULTI CQE 必须带 `flags==0x2(F_MORE)`；非 MULTI TIMEOUT CQE 必须 `flags==0`；0ms MULTI 一次 enter 不得无限刷 CQE；
    `MULTISHOT|ABS` 必须 `-EINVAL`；取消后不得继续复报。
18. 不得伪造 ETIME_SUCCESS 成功：带 `0x20` 到期结果必须仍是 `res==-62`（不得改成 0 假绿）。
19. 不得破坏既有 io_uring 语义与等待：T66 POLL_ADD/POLL_REMOVE、T53 GETEVENTS 重放、既有同步 opcode 断言 0 failed；
    新增扫描不得覆盖 `sq_head`、不得改变既有 opcode 单 CQE 口径；table 清空不得漏。
20. 不得引入编译告警或碰红线：八档与 `warn_gate` OK；不改系统调用号表、不碰 17 个 WIP 文件；不加假绿/跳过断言。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_TIMEOUT(11)`/`LX_URING_OP_TIMEOUT_REMOVE(12)` 与
  `LX_URING_TIMEOUT_ABS(1)`/`LX_URING_TIMEOUT_BOOTTIME(4)`/`LX_URING_TIMEOUT_REALTIME(8)`/`LX_URING_TIMEOUT_ETIME_SUCCESS(0x20)`/`LX_URING_TIMEOUT_MULTISHOT(0x40)`/`LX_URING_TIMEOUT_MAX(16)` 常量；
  `lx_uring_timeout_t`（used/multi/deadline_ms/interval_ms/user_data）加入 `lx_uring_t` 的 `tmo[16]`；
  `lx_uring_op_supported` 加 op11/op12（八档全编入，40→42 / 43→45 位）；`lx_uring_exec` 的 TIMEOUT/TIMEOUT_REMOVE case（prep/判序/归一化/登记/取消）；
  顶层 SQE flags 校验扩展（op11 放行 FIXED_FILE|IO_LINK，op12 仅 IO_LINK、FIXED_FILE 回 `-EINVAL`）；
  `lx_uring_timeout_scan` 在 enter 普通路径与 GETEVENTS 重放路径扫描到期写 CQE（multi 带 F_MORE、每扫描每条目至多 1 条）；
  enter 阻塞等待时间片按最早 deadline 收紧；`lx_uring_clear_tables` 清 `tmo[]`。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t67` 与 main 接线；旧 probe keep 集与 `T61 G` 的 op11/op12 断言订正（42/45）。
- 路线图 §3/§3.1/§3.2/§3.4/§4/§7 与 `docs/已知限制.md` 回填。
