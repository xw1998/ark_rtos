# T73：io_uring 异步族核心：FUTEX_WAIT(51) / FUTEX_WAKE(52) / FUTEX_WAITV(53)（选型与判据，起批前冻结）

日期：2026-12-17　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T72 后本层 io_uring 的 `FUTEX_WAIT(51)` / `FUTEX_WAKE(52)` / `FUTEX_WAITV(53)` 仍落 `res=-EINVAL`（probe 位为 0）；
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t73_probe3.c`/`t73_probe4.c` 实测补齐其受限
真实现：复用本层既有 futex 键（分页物理帧+页内偏移 / MPU 模式 VA）与 `lx_futex_wake_key` 唤醒原语，扩展其扫描本层
io_uring pending 表 `fut[]` 与 WAITV 元素池 `s_uring_futv[]`；`FUTEX_WAIT` 读 word 不等即 `-EAGAIN`、相等登记每环固定
16 槽 pending 表 `fut[]`（满 `-ENOMEM`）；`FUTEX_WAKE` 同步计数唤醒本层 futex 等待者（syscall WAIT/WAITV 与 io_uring
WAIT/WAITV）并返回实际唤醒数；`FUTEX_WAITV` 提交时逐项校验 128 元素内 `struct futex_waitv`、全部匹配则登记 pending，
被唤醒时 CQE `res`=被唤醒元素下标（0-based）；扩展 T68 `ASYNC_CANCEL` 扫 `fut[]`；三个 opcode 八档全编入；边界如实写明。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，每用例 fresh ring，`io_uring_setup` 回填 `sq_off/cq_off` 手工环，`syscall(425/426/427)`；
`t73_probe3.c` + `t73_probe4.c`；`IORING_REGISTER_PROBE` 在 T72 口径下 op51/52/53 位为 0）：

| 用例 | WSL 6.18 实测 | 本层现状（T72） | 本批判定 |
|------|---------------|------------------|---------|
| 候选取舍 | 残余 opcode：`LINK_TIMEOUT(15)` 依赖 IO_LINK 链语义、`PROVIDE_BUFFERS(31)/REMOVE_BUFFERS(32)` 需 pbuf 环、`READ_MULTISHOT(49)` 需多-shot、`WAITID(50)` 需子进程等待、`RECV_ZC(58)` 需 zcrx 注册；`FUTEX_WAIT/WAKE/WAITV`(51..53) 的完成语义 = futex 键/位集/唤醒计数 + 等待队列跨唤醒，本层已有完整 `lx_futex_*` 键/位集/`lx_futex_wake_key` 与 syscall `FUTEX_WAIT/WAKE/WAITV`、T66/T67/T72 pending 表 + enter 惰性扫描 + T68 ASYNC_CANCEL 范式 | 本层已有 `lx_futex_key_task`/`lx_futex_wake_key`/`lx_futex`/`lx_futex_waitv`（`s_fw[]`）、每环 `poll[16]`/`epw[16]`/`tmo[16]` pending 表与扫描接线、`xcqe[]` 取消追加 CQE | **选 FUTEX_WAIT(51)/FUTEX_WAKE(52)/FUTEX_WAITV(53)，八档全编入；其余残余 opcode 本批不动** |
| opcode 号与位 | op51/52/53 位=0 | 51/52/53 走 `default` → `res=-EINVAL` | **`LX_URING_OP_FUTEX_WAIT (51u)` / `LX_URING_OP_FUTEX_WAKE (52u)` / `LX_URING_OP_FUTEX_WAITV (53u)`；probe 位数 四档全 +3：都无 39→42、仅 SELECT 43→46、仅 SOCKET 50→53、SELECT+SOCKET 54→57** |
| 字段映射（WAIT/WAKE） | `sqe->addr@16`=futex 字地址；`addr2(off@8)`=expected val（WAIT）/ wake 数量（WAKE）；`addr3@48`=位集 mask；`fd@4`=futex2 flags；`user_data@32` 回显 | 无 | **同：`addr@16` 字地址、`off@8` val/want、`addr3@48` mask、`fd@4` futex2 flags（**不是文件描述符**）；`user_data` 回显** |
| 字段映射（WAITV） | `addr@16`=`struct futex_waitv*` 数组、`len@24`=nr（1..128）；`nr=0`/`nr=129` → `-EINVAL` | 无 | **同：`addr@16` 用户数组、`len@24`=nr，`nr==0 || nr>128` → `-EINVAL`；每项 24B `struct futex_waitv { u64 val; u64 uaddr; u32 flags; u32 __reserved; }`** |
| prep 闸门 | WAIT/WAKE：`len=1`/`rw_flags(f28)=1`/`buf_index=1`/`personality=1`/`splice_fd_in=1` 任一非 0 → `-EINVAL(-22)`；`ioprio=1` → `-EINVAL`；WAITV：`fd`/`off`/`rw_flags`/`buf_index`/`personality`/`splice_fd_in`/`addr3` 任一非 0 → `-EINVAL`、`ioprio=1` → `-EINVAL` | 顶层 SQE flags 白名单按 opcode 放行 `IO_LINK` | **同：WAIT/WAKE：`len`/`f28`/`bindex`/`sin`/`person`/`ioprio` 非 0 → `-EINVAL`；WAITV：再加 `fd`/`off`/`addr3` 非 0 → `-EINVAL`** |
| futex2 flags 校验 | WAIT：fd=0(U8)/1(U16)/3(U64)/0x10 → `-EINVAL`；fd=0x06/0x86/0x8E(NUMA) → `-EINVAL`；fd=0x0A/0x8A(MPOL) → **接受**（word 匹配则 pending，不等 `-EAGAIN`）；WAKE：fd=2 合法；fd=0x06/0x0A/0x86/0x8A/0x8E → **接受并忽略**；fd=0x8F(size=3) → `-EINVAL`；WAITV 元素 flags=1 / 0(U8) / 0x06/0x86(NUMA) → `-EINVAL`，flags=0x0A(MPOL) → 接受 | 无 | **同：flags 合法位掩码 `0x8F`（`SIZE_MASK 0x3 | NUMA 0x4 | MPOL 0x8 | PRIVATE 0x80`），`(flags & ~0x8F)!=0` → `-EINVAL`；`(flags & 0x3)!=2`（必须 U32=0x2）→ `-EINVAL`；WAIT/WAITV 的 NUMA 位(0x04) → `-EINVAL`（无 NUMA 节点语义，本层边界）；WAKE 的 NUMA/MPOL 接受并忽略（边界：无节点过滤）** |
| 32 位值域 | val/mask（WAIT/WAKE）与元素 val（WAITV）高 32 位非 0 → `-EINVAL`；WAKE `val=0x80000000`/`0xFFFFFFFF` → 0（不拒绝）；`val=0x100000000` → `-EINVAL` | 无 | **同：`(val>>32)!=0` 或 `(mask>>32)!=0` → `-EINVAL`；`val` 截低 32 位，`want=(val>0x7FFFFFFF)?0x7FFFFFFF:(int32)val`** |
| 地址校验与判序 | `addr=0`（WAIT/WAKE/WAITV）→ `-EFAULT(-14)`；`addr`/元素 `uaddr` 未 4 字节对齐 → `-EINVAL`；WAIT：`word!=val` → `-EAGAIN(-11)`（先于 mask==0？实测 word5!=val6 + mask=ALL → `-EAGAIN`；word5==val5 + mask=0 → `-EINVAL`；`if (!iof->futex_mask) return -EINVAL;` 先于读 word）；WAKE：`mask=0` → `-EINVAL`（先于地址检查？实测 addr=0+mask=ALL → `-EFAULT`；mask=0 正常地址 → `-EINVAL`，且 `futex_wake` `if(!bitset) return -EINVAL`） | 本层 syscall futex 已有 `lx_futex_get_word`/`lx_futex_key`（窗口外 `~0UL` → `-ENOSYS`） | **同：prep 闸门 → flags 值域 → `(uaddr & 3)!=0` → `-EINVAL`；`uaddr==0`/copy_from_user 失败 → `-EFAULT`；key==`~0UL` → `-ENOSYS`；WAIT：先查 `mask==0` → `-EINVAL`，再读 word 比较不等 → `-EAGAIN`；WAKE：先 `mask==0` → `-EINVAL`，再读 word 验证地址（`-EFAULT`），key 后调 `lx_futex_wake_key`** |
| WAIT 挂起与唤醒 | 匹配（word==val）→ pending 无 CQE；WAKE 同 key 且 `(wait_mask & wake_mask)!=0` 命中 → WAIT CQE `res=0`；位集 `WAIT mask=0xF0 + WAKE mask=0x0F` → WAKE res 0、WAIT 仍 pending；`WAKE mask=0xF0` → res 1、WAIT CQE res 0；2 个 WAIT pending：`WAKE val=0` → 0 不醒，`WAKE val=5` → res 2、两 WAIT 各 CQE res 0；pending WAIT 被 `ASYNC_CANCEL(ud)` → 取消 CQE `res=1` + 目标 CQE `res=-125(-ECANCELED)` | `lx_futex_wake_key(key,want,mask)` 已有 syscall 任务 WAIT + waitv `s_fw[]` 扫描，mask==0 → `-EINVAL`，返回总唤醒数 | **同：WAIT 匹配登记每环固定 16 槽 `fut[]`（`kind=0`, `key`, `mask`, `user_data`, `woken=0`）返回 `EXEC_PENDING`；`lx_futex_wake_key` 扩展扫描所有环 `s_uring[oi].fut[]`（`used && !woken`；WAIT 项 `key==fut->key && (fut->mask & mask)!=0`），置 `woken=1`、`woke++`，受 `woke < want` 限制；表满 16 槽 → `-ENOMEM`** |
| private/shared 键 | WAIT private(0x82) + WAKE shared(2) → 0 不醒；WAKE private(0x82) → 1 醒；WAIT shared(2) + WAKE private → 0；WAKE shared → 1 醒（键隔离）；syscall `FUTEX_WAKE_PRIVATE` 唤醒 io_uring WAIT private（CQE res 0）；io_uring WAKE shared/private 分别唤醒 syscall `FUTEX_WAIT`/`FUTEX_WAIT_PRIVATE` 线程（ret 0，WAKE res 1） | 本层 syscall futex 把 `PRIVATE_FLAG` 从 op 掩掉、只用 uaddr 物理帧+偏移（或 VA）单键空间，不区分 private/shared | **沿用本层单键空间（不区分 private/shared，边界：private/shared 可互唤醒，与 WSL 隔离不同）；io_uring 与 syscall 之间跨路径唤醒一致** |
| WAITV 元素与唤醒 | 元素 `__reserved=1` → `-EINVAL`；元素 `uaddr` 未对齐 → `-EINVAL`；元素 val 高 32 位 → `-EINVAL`；元素 `uaddr=0` → `-EFAULT`；任一元素 word 不匹配 → `-EAGAIN`；2 元素 pending，WAKE 第二元素 → WAKE res 1、WAITV CQE `res=1`（被唤醒下标）；单元素 0x82 pending + WAKE 0x82 → WAKE res 1、WAITV CQE `res=0`；pending WAITV + ASYNC_CANCEL → 取消 CQE res=1 + 目标 CQE `-125` | syscall `lx_futex_waitv` 有 `s_fw[]` 池（`LX_FW_MAX=128u`/`LX_FW_SLOTS=2u`） | **io_uring WAITV 用独立全局 4 槽元素池 `s_uring_futv[4]`（每槽 128 个固化键 + nr），提交时逐项拷贝校验并算键，任一不等 → `-EAGAIN` 不登记、资源满（每环 `fut[16]` 满或池满）→ `-ENOMEM`；被唤醒时记录首个匹配元素下标 `wake_idx`（条目仅计 1 次唤醒），CQE `res=wake_idx`（0-based）；`futex_wake_key` 对 WAITV 条目扫 `key[0..nr)` 命中即 `woke++`** |
| 重复 uaddr 校验 | 未单测（syscall waitv 口径为重复 uaddr → `-EINVAL`） | syscall `lx_futex_waitv` 有对应校验 | **沿用 syscall 口径：WAITV 数组内重复 uaddr → `-EINVAL`** |
| 异步取消 | pending WAIT/WAITV 被 `ASYNC_CANCEL(ud)`：目标 CQE `res=-125(-ECANCELED)`；取消主 CQE 单条命中 WSL 实测 `res=1` | T68 已扫 `poll[]`（SELECT 档）、`epw[]`（SELECT 档）与 `tmo[]` | **同：ASYNC_CANCEL 增加扫 `fut[]`（无条件）；匹配：ANY 全匹配、FD 位不匹配（futex 无文件）、OP 位 WAIT 项比对 51、WAITV 项比对 53、USERDATA 位比对 `fut->user_data`；命中追加 `-ECANCELED` 到 `xcqe[]`、清条目（WAITV 释放池槽）；**主 CQE 返回沿用 T68 既有口径（单条命中 0 / 无命中 `-ENOENT` / ALL|ANY 命中数），WSL 单条命中 res=1 记为差异**；扫描序 poll → epw → timeout → fut** |
| SQE flags | WAIT/WAKE：`0x1(FIXED)` 接受（fd 不作文件解析）`res` 正常；`0x2(DRAIN)`/`0x4(LINK)`/`0x8(HARDLINK)`/`0x40(CQE_SKIP)` → 完成推迟（当次无 CQE）；`0x10(ASYNC)` 接受 `res=0`；`0x80` → `-EINVAL(-22)` | 顶层白名单按 opcode 放行 `IO_LINK`，`FIXED_FILE` 走 pick_file | **同：futex opcode 的 `fd` 是 futex2 flags 不是文件描述符，忽略 `is_fixed`、不调用 `lx_uring_pick_file`；顶层白名单把 51/52/53 加入 `IO_LINK` 放行；`FIXED_FILE` 位放行但忽略；`0x80` 等未知位 → `-EINVAL`；WSL 的 DRAIN/HARDLINK/ASYNC/CQE_SKIP 记边界** |
| 编译告警/档位 | — | — | **八档全编入（不挂 SELECT/SOCKET 守卫）：probe 计数 都无 39→42、仅 SELECT 43→46、仅 SOCKET 50→53、SELECT+SOCKET 54→57；八档 0 告警** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `FUTEX_WAIT(51)`/`FUTEX_WAKE(52)`/`FUTEX_WAITV(53)` 三个 opcode，八档全编入：probe 计数四档全 +3（都无 39→42、
   仅 SELECT 43→46、仅 SOCKET 50→53、SELECT+SOCKET 54→57）；`LINK_TIMEOUT(15)`/`PROVIDE_BUFFERS(31)`/`REMOVE_BUFFERS(32)`/
   `READ_MULTISHOT(49)`/`WAITID(50)`/`RECV_ZC(58)` 仍为 0。
2. 本层没有内核异步 worker：`FUTEX_WAIT` 匹配或 `FUTEX_WAITV` 全部匹配时登记每环固定 16 槽 pending 表 `fut[]`（满 → `-ENOMEM`，
   同 T66/T67/T72 定长表边界）；被唤醒后不主动写 CQE，只在下次 `io_uring_enter`（普通路径与 GETEVENTS 重放路径）扫描本环
   `fut[]` 时写出（CQ 满计 overflow 丢弃并清条目）。若提交者任务正阻塞在该环 `io_uring_enter` GETEVENTS 等待
   （`s_uring_wait[task-1].used` 且 `oi` 匹配），`lx_futex_wake_key` 命中时 `arkrtos_task_wakeup_internal` 唤醒它去重扫——
   与 T66/T67/T72 惰性扫描口径一致，两次 enter 之间唤醒不主动写 CQE，记为边界。
3. futex 键在提交时固化（分页模式物理帧+页内偏移，MPU 模式 VA），不在唤醒时重算；从提交到唤醒期间页面被换出/映射变化的
   极端情形与 Linux futex_q 取键后固定语义对齐，记为边界；键 `==~0UL`（窗口外）→ `-ENOSYS`。
4. `FUTEX_WAIT`/`FUTEX_WAKE` 与 WAITV 沿用本层 syscall futex 单键空间（不区分 `PRIVATE`/`SHARED` 位）：private/shared 可互相
   唤醒（WSL 隔离，记为差异）；但 io_uring 与 syscall `FUTEX_WAIT/WAKE/WAITV` 之间跨路径唤醒一致（共用 `lx_futex_wake_key`）。
5. futex2 flags：合法位掩码 `0x8F`（`SIZE_MASK 0x3 | NUMA 0x4 | MPOL 0x8 | PRIVATE 0x80`），`(flags & ~0x8F)!=0` 或
   `(flags & 0x3)!=2`（必须 U32）→ `-EINVAL`；`FUTEX_WAIT`/`FUTEX_WAITV` 的 NUMA 位（0x04）→ `-EINVAL`（本层无 NUMA 节点语义，
   对齐 WSL 实测）；`FUTEX_WAKE` 的 NUMA 位与 MPOL 位（0x0A/0x8A 等）接受并忽略（WSL 接受，记为边界：无节点/内存策略过滤）；
   WAIT/WAITV 的 MPOL 位接受并忽略（WSL 接受）。
6. 32 位值域：val/mask（WAIT/WAKE）与元素 val（WAITV）高 32 位非 0 → `-EINVAL`；`WAKE` 的 `val` 截低 32 位，`want` 取
   `(val>0x7FFFFFFF)?0x7FFFFFFF:(int32)val`（WSL `val=0x80000000`/`0xFFFFFFFF` 回 0 不拒绝）。
7. 地址与判序：`(uaddr & 3)!=0` → `-EINVAL`；`uaddr==0`/copy_from_user 读 word 失败 → `-EFAULT`；`FUTEX_WAIT` 先查 `mask==0`
   → `-EINVAL` 再读 word 比较（不等 → `-EAGAIN`）；`FUTEX_WAKE` 先查 `mask==0` → `-EINVAL` 再读 word 验证地址（`-EFAULT`）、
   算键调 `lx_futex_wake_key`；`FUTEX_WAITV` 逐项校验（flags/`__reserved`/对齐/val 高 32 位/重复 uaddr → `-EINVAL`，读 word
   失败 → `-EFAULT`，任一 word 不等 → `-EAGAIN` 不登记）。
8. `FUTEX_WAKE` 同步唤醒：`lx_futex_wake_key(key,want,mask)` 在既有 syscall 任务 WAIT + syscall waitv `s_fw[]` 扫描之后，
   追加扫描所有环 `s_uring[oi].fut[]`（`used && !woken`）：WAIT 项 `key==fut->key && (fut->mask & mask)!=0`；WAITV 项扫
   `s_uring_futv[vslot].key[0..nr)` 命中首个匹配下标记 `wake_idx`（条目仅计 1 次唤醒）；命中置 `woken=1`、`woke++`，受
   `woke < want` 限制；`want==0` 不唤醒直接返回 0；返回值 = 总唤醒数（syscall + io_uring）。
9. `FUTEX_WAITV`：元素池 `s_uring_futv[4]`（每槽 128 键 ≈ 1KB，总 ≈ 4.1KB）+ 每环 `fut[16]`，静态 RAM 总增 ≈ 6KB
   （A7 8MB RAM 可承受；若 A7 LX 档因镜像布局变化出现 `[LX] win` 被节拍劈开的既有 `arkrtos_log.c` 无锁缺陷假红，
   按 T72 先例处理并如实记录，本批不改 WIP 文件 `arkrtos_log.c`）；被唤醒 CQE `res` = 被唤醒元素下标（0-based；单元素 res=0，
   第二元素 res=1）；提交者取消/关闭环时释放池槽。
10. `ASYNC_CANCEL` 扫描序扩展为 poll → `epw[]` → timeout → `fut[]`：FD 位对 futex 条目不匹配；OP 位 WAIT 项比对 `51`、
    WAITV 项比对 `53`；`USERDATA`/`USER_DATA` 位比对 `fut->user_data`；命中追加 CQE `res=-ECANCELED(-125)` 并清条目
    （WAITV 释放池槽）；**主 CQE 返回沿用 T68 既有口径（单条命中 `res=0` / 无命中 `-ENOENT` / ALL|ANY 命中数），WSL 6.18
    探针实测单条取消主 CQE `res=1`，记为差异**。
11. SQE flags：futex opcode 的 `fd@4` 是 futex2 flags 不是文件描述符，忽略 `is_fixed`、不调用 `lx_uring_pick_file`；
    `FIXED_FILE(0x1)` 接受并忽略；`IO_LINK(0x4)` 放行并忽略链语义（同 T65–T72）；`0x80` 等未知位 → `-EINVAL`；
    WSL 实测 `DRAIN(0x2)`/`HARDLINK(0x8)`/`ASYNC(0x10)`/`CQE_SKIP(0x40)` 行为记边界（本层一律 `-EINVAL` 或按未知位拒绝）；
    WAIT/WAITV 不支持信号 `-EINTR`（Linux 同）；futex ops 无超时（Linux 同）。
12. 关闭/释放环时 `fut[]` 清零并释放该环占用的 `s_uring_futv[]` 池槽（与 `poll[]`/`tmo[]`/`epw[]` 同处 teardown），不泄漏、
    不残留；`lx_uring_clear_tables` 同步清零。
13. 宿主用例覆盖字段闸门、flags 值域（U32/NUMA/MPOL/PRIVATE/非法位）、val/mask 高 32 位、对齐与 `-EFAULT`、判序
    （prep → 地址 → flags → mask → word）、`WAIT` 不等 `-EAGAIN`/匹配 pending/`mask==0` `-EINVAL`/表满 `-ENOMEM`、
    `WAKE` 计数与位集匹配/`val=0`/`mask==0`/`want` 截断、`WAITV` 1..128 与 0/129、元素校验（flags/`__reserved`/对齐/val 高 32/
    重复 uaddr/坏地址）、任一不等 `-EAGAIN`、池满 `-ENOMEM`、被唤醒 CQE res 下标（0 与 1）、跨 syscall 唤醒（syscall WAKE
    唤醒 io_uring WAIT/WAITV；io_uring WAKE 唤醒 syscall WAIT/WAITV）、`ASYNC_CANCEL`（ud/OP 位/FD 不匹配/ANY）取消 WAIT 与
    WAITV、`IO_LINK`/`FIXED_FILE`/`0x80`、`io_uring_enter` 普通与 GETEVENTS 重放扫描、CQ 满 overflow、清表/关环释放池槽、
    probe 计数 42/46/53/57。
14. 旧 `T52`/`T54 E`/`T55 H`/`T56 G`/`T57 H`/`T58 J`/`T59 H`/`T60 I`/`T61 G`/`T63 A`/`T64 A`/`T65 A`/`T66 A`/`T67 A`/
    `T68 A`/`T69 P`/`T70 P`/`T72` 段 probe keep 集订正：加 op51/52/53 断言（四档均 1），计数 都无 39→42、仅 SELECT 43→46、
    仅 SOCKET 50→53、SELECT+SOCKET 54→57；不改系统调用号表、不触碰 17 个用户 WIP 文件。
15. 本批按用户指示**全部做完（实现+宿主用例+八档+三门禁）后一次性跑全量 `ci_gate.py --jobs 8`**（含 `coverage_gate` 与
    `doc-index`；覆盖率基线 97.60 只升不降、不改阈值、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t73` 经 `io_uring_setup`/`io_uring_enter` 入口断言，八档全编入全档执行真路径）：
1. probe 与档位：八档 `REGISTER_PROBE` 计数为 都无 42 / 仅 SELECT 46 / 仅 SOCKET 53 / SELECT+SOCKET 57；四档 op51/52/53=1；
   旧 T52/T54 E/…/T70 P/T72 keep 集与计数同步订正并断言 op51/52/53。
2. `FUTEX_WAIT` 成功/挂起面：word 匹配且 mask 非 0 → 登记 pending 当次无 CQE；提交 `FUTEX_WAKE` 同 key 命中 → WAKE CQE `res==1`，
   后续 `io_uring_enter(fd,0,0,0)` 扫描 → WAIT CQE `res==0` 且 user_data 回显；`WAIT mask=0xF0` + `WAKE mask=0x0F` → WAKE `res==0`、
   WAIT 仍 pending，再 `WAKE mask=0xF0` → `res==1`、WAIT CQE `res==0`；2 个 WAIT pending：`WAKE val=0` → `res==0` 不醒，
   `WAKE val=5` → `res==2`、两 WAIT 各 CQE `res==0`（高于挂起数的 `want` 只返回实际唤醒数）。
3. `FUTEX_WAIT` 错误面：word 不等 → `-EAGAIN(-11)`；word 相等 + `mask==0` → `-EINVAL`；`addr=0` → `-EFAULT`；`addr` 未对齐
   → `-EINVAL`；16 槽全挂起后第 17 条 → `-ENOMEM`。
4. `FUTEX_WAKE` 面：`mask==0` → `-EINVAL`；`val=0` → `res==0`；无等待者 → `res==0`；`addr=0` → `-EFAULT`；未对齐 → `-EINVAL`；
   `fd=0x06/0x0A/0x86/0x8A/0x8E` 接受、`fd=2` 合法、`fd=0x8F`/`fd=0`/`fd=1`/`fd=3` → `-EINVAL`；`val=0x80000000`/`0xFFFFFFFF` → `res==0`；
   `val=0x100000000`/`mask=0x100000000` → `-EINVAL`。
5. flags 闸门面：WAIT：`fd=0/1/3/0x10` → `-EINVAL`，`fd=0x06/0x86/0x8E`（NUMA）→ `-EINVAL`，`fd=0x0A/0x8A`（MPOL）→ 接受
   （word 匹配 pending / 不等 `-EAGAIN`），`fd=0x82/0x02`（PRIVATE/SHARED）接受；WAIT/WAKE/WAITV `fd`/`len`/`rw_flags`/`buf_index`/
   `personality`/`splice_fd_in`/`ioprio` 非 0 分别单测 → `-EINVAL`；WAITV 再加 `off`/`addr3` 非 0 → `-EINVAL`。
6. `FUTEX_WAITV` 面：`nr=0`/`nr=129` → `-EINVAL`；`addr=0` → `-EFAULT`；1 元素匹配 → pending 无 CQE；2 元素 pending 后 WAKE
   第二元素 → WAKE `res==1`、WAITV CQE `res==1`（被唤醒下标）；单元素 `0x82` pending + WAKE `0x82` → WAKE `res==1`、WAITV CQE
   `res==0`；任一元素 word 不等 → `-EAGAIN` 不登记；元素 `flags=1`/`flags=0(U8)`/`flags=0x06/0x86(NUMA)` → `-EINVAL`；
   `flags=0x0A(MPOL)` 接受；`__reserved=1` → `-EINVAL`；元素 `uaddr` 未对齐 → `-EINVAL`；元素 val 高 32 位 → `-EINVAL`；
   元素 `uaddr=0` → `-EFAULT`；重复 uaddr → `-EINVAL`；每环 `fut[16]` 满或全局 4 槽池满 → `-ENOMEM`。
7. 跨路径唤醒面：syscall `FUTEX_WAKE_PRIVATE` 唤醒 io_uring `FUTEX_WAIT`（private）→ WAIT CQE `res==0`；io_uring `FUTEX_WAKE`
   shared(2)/private(0x82) 分别唤醒 syscall `FUTEX_WAIT`/`FUTEX_WAIT_PRIVATE` 线程（线程 ret 0，WAKE CQE `res==1`）；
   io_uring WAKE 唤醒 syscall `FUTEX_WAITV` 等待项（共用键与 `s_fw[]` 口径）。
8. 取消面：挂起 WAIT `ud=0x777` 后提交 `ASYNC_CANCEL(addr=0x777)` → 追加 `ud==0x777 res==-ECANCELED(-125)` CQE、条目清除不再出 CQE；
   `OP` 位（len 低 8 位=51/53）匹配；`FD` 位不匹配 futex 条目（`-ENOENT`）；取消 WAITV 同时释放池槽（池可复用）。
9. 扫描与清理面：`io_uring_enter` 普通路径与 GETEVENTS 重放路径均扫描 `fut[]` 写出 CQE；CQ 满计 overflow 丢条目并清条目；
   关闭环后重开新环，`ASYNC_CANCEL(ANY)` 不命中旧环 `fut[]` 残留，WAKE 不唤醒旧环残留条目。
10. SQE flags 面：`0x1(FIXED)` 接受（不解析 fd 为文件）；`IO_LINK(0x4)` 放行并完成；`0x80` 未知位 → `-EINVAL`。
11. 不回归面：T52～T72 既有 io_uring opcode 用例（POLL_ADD/EPOLL_WAIT/TIMEOUT/ASYNC_CANCEL/MSG_RING/READV_FIXED/PIPE 等）
    与 syscall futex 用例 0 failed；`lx_futex_wake_key` 扩展后 syscall `FUTEX_WAKE`/`FUTEX_WAKE_BITSET` 计数不变。
12. 反假绿——不得假成功：WAIT 必须真读 word 比较（不等 `-EAGAIN`）且真挂起（断言当次无 CQE），不得直接回 `res=0`；
    WAKE 返回数必须等于真实置 `woken` 的等待者数（含位集过滤与 `want` 上限），不得虚报；WAITV CQE res 必须等于真实被唤醒
    元素下标，不得恒 0；pending 完成必须由后续 enter 扫描或 GETEVENTS 重放触发。
13. 反假绿——错误面不得缺：`-EINVAL`/`-EFAULT`/`-EAGAIN`/`-ENOSYS`/`-ENOMEM`/`-ECANCELED`/`-ENOENT` 与 §1.2 判序与资源
    边界一致；8 个以上 `FUTEX_WAITV` 并发/池满必须真实 `-ENOMEM`。
14. 反假绿——不得引入告警：八档 0 failed；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 全量零告警；
    `icount_stack_gate` 10 passed / 0 failed；`tools/qemu_a7_linux_gate.py` 通过。
15. 反假绿——覆盖率与范围：全量 `ci_gate.py --jobs 8 --timeout 2400` 须 0 failed、`coverage_gate` ≥97.60（禁 `--update`、
    不改阈值）、`doc-index` 通过（`api-doc` 因用户 WIP 注释预期 stale 失败，如实说明）；不改系统调用号表、不碰 17 个用户
    WIP 文件；`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 保持纯 CRLF，
    `docs/README.md`/`docs/README.en.md`/`docs/已知限制.md` 保持纯 LF，本判据文档纯 CRLF。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_FUTEX_WAIT(51u)`/`LX_URING_OP_FUTEX_WAKE(52u)`/`LX_URING_OP_FUTEX_WAITV(53u)`
  与 futex2 flags 常量；`lx_uring_fut_t`/`lx_uring_futv_t` 类型、`s_uring_futv[4]` 池、`lx_uring_t.fut[16]` 表与 teardown 清零；
  `lx_uring_op_supported` 无条件加 51/52/53（更新注释计数）；顶层 sflags `IO_LINK` 白名单加 51/52/53；`lx_uring_exec` 三个
  case（忽略 `is_fixed`、`fd` 当 futex2 flags）；`lx_futex_wake_key` 扩展扫 `s_uring[].fut[]`+`s_uring_futv[]` 并唤醒
  `s_uring_wait` 阻塞任务；`lx_uring_futex_scan` 与 `io_uring_enter` 普通/GETEVENTS 重放两处扫描接线；`lx_uring_clear_tables`
  清表与释放池；`ASYNC_CANCEL` 扩展扫 `fut[]`。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t73`（含 `t_t73cov` 如需）与 main 接线；旧各批 probe keep 集/计数订正。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
