# T39：OFD 记录锁——F_OFD_GETLK / F_OFD_SETLK / F_OFD_SETLKW 按打开文件描述记账的字节锁（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T38 已把打开文件描述表 `s_ofd[]` 落地，但 fcntl 的记录锁仍只有 POSIX 三档
（`F_GETLK`/`F_SETLK`/`F_SETLKW`，按**进程槽 + 路径**记账），源码注释明确写着
「没有 OFD 锁与租约（F_OFD_* / F_SETLEASE 回 -EINVAL）」。本批在既有
`lx_rslk_*` 锁表上扩展**锁身份**（新增 `is_ofd`；POSIX 锁 owner = 进程槽 + 1，
OFD 锁 owner = OFD 号），把 `F_OFD_GETLK(36)`/`F_OFD_SETLK(37)`/`F_OFD_SETLKW(38)`
改成真实现：同 OFD 不冲突、不同 OFD 冲突、OFD 锁与 POSIX 锁（即使同一进程）互相
冲突；OFD 锁在**最后一个 OFD 引用关闭**（`refs` 归零）时释放，不随任意同路径 fd
关闭释放；进程槽重置只清 POSIX 锁。不改号表、不动 VFS、不动用户 WIP 文件。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| `F_OFD_GETLK(36)`/`F_OFD_SETLK(37)`/`F_OFD_SETLKW(38)` | `lx_fcntl` default 分支 → `-EINVAL` | **改（真实现，复用 `lx_rslk_*` 表）** | T38 的 OFD 表已提供稳定身份号，OFD 锁是它最自然的延伸；默认宿主档用两次独立 `open` 就能造冲突，真可验证 |
| `F_GETLK(5)`/`F_SETLK(6)`/`F_SETLKW(7)`（POSIX 锁） | 按进程槽 + 路径记账 | **语义不动，冲突判定扩展** | POSIX 锁仍按进程槽、仍「关任意同路径 fd 即全放」；只是查冲突时 OFD 锁算「另一个身份」——Linux 同义 |
| `F_SETLEASE(1024)`/`F_GETLEASE(1025)` | default → `-EINVAL` | **不动（仍 `-EINVAL`）** | 租约需要「报文/写者触发破坏 + 向租约持有者发信号 + 宽限期」通路，本层没有；硬做就是假通过 |
| `flock(BSD 整文件锁)` | 独立表 `s_flock[]` 按 `(进程槽, ofd)` | **不动** | Linux 里 flock 与记录锁是两套互不查询的锁；既有断言全部原样保留 |
| 锁表容量 | `LX_RSLK_MAX = 8u` 共 8 格 | **不动（POSIX 与 OFD 共用 8 格）** | 满表回 `-ENOLCK`，不淘汰别人的锁、不半截修改（先数后改） |
| `F_OFD_*` 输入 `l_pid` | 不检查 | **新增判序：`l_pid != 0` → `-EINVAL`** | Linux v6.6 `fcntl_getlk`/`fcntl_setlk` 对 `F_OFD_GETLK`/`F_OFD_SETLK`/`F_OFD_SETLKW` 都要求调用方给的 `l_pid` 为 0 |
| `F_OFD_GETLK` 输入 `F_UNLCK` | 不适用 | **沿用 `-EINVAL`** | v6.6 内核 `fcntl_getlk` 只接受 `F_RDLCK`/`F_WRLCK`；扩展 `F_UNLCK` 的提案未合入主线 |
| OFD 锁的 `l_pid` 记录 | 不适用 | **记录创建者任务号，冲突时如实回填** | v6.6 `flock64_to_posix_lock` 设 `fl_pid = current->tgid`，OFD 只改 `fl_owner`；不伪造 `-1`；无 PID 命名空间 |
| 记录锁文件对象范围 | 仅 `LX_FD_FILE` 且 `path[0] != 0` | **不动** | 管道/套接字/目录/memfd/控制台本体仍 `-EINVAL`；坏 fd 仍先 `-EBADF` |
| 其它号 | T38 等已冻结 | **不动** | 不同批 |

### 1.2 诚实边界

1. **共用一张 8 格表**：POSIX 记录锁与 OFD 记录锁共用 `s_rslk[LX_RSLK_MAX=8]`，
   满表一律 `-ENOLCK` 且先数后改（不半截修改、不淘汰别人的锁）。
2. **只落普通文件**：仅 `kind == LX_FD_FILE` 且 `path[0] != 0` 的 fd；管道、套接字、
   目录、memfd、控制台本体（`idx = -1`）都 `-EINVAL`；坏 fd 在 cmd 判定之前
   `-EBADF`。
3. **文件身份是路径**：硬链接 / 绑定挂载那种「不同路径、同一文件」仍分不出来
   （沿用既有已知限制）。
4. **`struct flock` 仍是 64 位 asm-generic 布局、偏移仍是 32 位**：高 32 位必须
   符号扩展，否则 `-EINVAL`；区间上界 32 位，`l_len == 0` 到 EOF。
5. **无死锁检测**：`F_OFD_SETLKW` 冲突时按 `LX_WAIT_SLICE_MS` 时间片挂起重放，永不
   回 `-EDEADLK`；有待处理未屏蔽信号时 `-EINTR`；端口不能重放时 `-ENOSYS`。
6. **`l_pid` 口径**：OFD 锁创建时记录创建任务的任务号（`arkrtos_current_task_id`），
   `F_OFD_GETLK` 冲突时原样回填该值（对应 Linux `fl_pid = current->tgid`）；不做
   PID 命名空间换算，也**不伪造 `-1`**。调用方传入的 `l_pid` 必须为 0，否则 `-EINVAL`。
7. **不实现租约**：`F_SETLEASE`/`F_GETLEASE` 仍 `-EINVAL`；不做 lease break 信号、
   宽限期与挂起写者。
8. **OFD 号是 uint16 单调递增**：回绕到 1 时旧 OFD 必已销毁（其 OFD 锁已随引用归零
   释放），活锁不会撞号。
9. **释放边界**：
   - OFD 锁只在 OFD 条目 **refs 归零**（最后一个引用 fd 关闭 / 进程槽重置退槽 /
     exec 关 CLOEXEC 槽 / 全量 reset）时整组释放（该 OFD 号在所有路径上的锁）；
   - 关闭同路径的**其它** fd 只释放该进程的 POSIX 锁，**不**释放 OFD 锁；
   - 进程槽重置只清该槽的 POSIX 锁，OFD 锁由该槽逐个 fd 还 OFD 引用触发（共享
     OFD 仍有别的引用时锁不丢）；
   - `arkrtos_linux_abi_reset()` 整表清 `s_rslk[]`/`s_rslk_wait[]` 兜底。
10. **身份判定**：锁条目新增 `uint8 is_ofd`，owner 仍 uint16；「同身份」=
    `is_ofd` 相同且 `owner` 相同。POSIX owner = 进程槽 + 1，OFD owner = OFD 号。
    因此 POSIX 锁与 OFD 锁（即便同一进程）永远视为不同身份、互相冲突；同一 OFD
    的 dup/继承副本共享同一把锁（可替换/切分/解锁，不与自身冲突）。
11. **`F_OFD_GETLK` 回填**：无冲突只把 `l_type` 置 `F_UNLCK`、其余字段不动；
    有冲突回填 `l_type`/`l_whence = SEEK_SET`/`l_start`/`l_len`/`l_pid`（起始偏移
    最小的冲突锁），与既有 `F_GETLK` 同一口径。

### 1.3 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`（CRLF-pure）：
  - 常量：新增 `LX_F_OFD_GETLK(36u)`、`LX_F_OFD_SETLK(37u)`、`LX_F_OFD_SETLKW(38u)`。
  - 锁表：`lx_rslk_t` 增 `uint8 is_ofd`；`lx_rslk_conflict`/`lx_rslk_cut`/
    `lx_rslk_install` 增加 `uint8 is_ofd` 参数并按「同 `is_ofd` 且同 `owner`」判同身份；
    `lx_rslk_release_path`/`lx_rslk_release_owner` 只清 `is_ofd == 0` 的 POSIX 条目；
    新增 `lx_rslk_release_ofd(uint16 ofd_id)` 清该 OFD 的全部锁并 `lx_rslk_wake_all()`。
  - 钩子：`lx_ofd_unref_by_idx` 在 `refs == 0` 清条目前保存 `id` 并调
    `lx_rslk_release_ofd(id)`（需在 OFD 段之前前向声明）。
  - `lx_fcntl_lock`：按 cmd 归一化 `is_get`/`is_ofd`/`is_setlk`；`F_OFD_*` 先校验
    输入 `l_pid != 0` → `-EINVAL`；owner 按 `is_ofd` 取 OFD 号或进程槽 + 1；其余
    GETLK/UNLCK/冲突/sleep 路径复用；`F_OFD_SETLKW` 同样支持 `-EINTR` 与重放。
  - `lx_fcntl`：switch 增三个 `case`（与 `LX_F_GETLK` 等共用 `lx_fcntl_lock`）。
  - `arkrtos_linux_abi_reset`：清空 `s_rslk[]` 与 `s_rslk_wait[]` 兜底（含在途
    SCM 快照持 OFD 的情形）。
- `kernelsrc/tests/test_linux_abi_host.c`（CRLF-pure）：新增 `t_t39()`，非 ARM 区
  末尾、`main` 中 `t_t38(&c);` 之后调用；FORK 档多进程槽段落用
  `#if (ARKRTOS_USE_LINUX_FORK == 1)` 守卫。
- 判据文档：本文 + `docs/README.md`/`docs/README.en.md`（LF-only）索引 +
  `docs/Linux二进制100%兼容-口径与路线图.md` §3/§3.2/§4/§7 回填 +
  `docs/已知限制.md` 记录锁相关行订正。

## 2. 判据（起批前冻结，逐条机械可判）

### 2.1 正向判据

1. **宿主用例全绿**：`t_t39()` 全部断言通过；旧断言原样通过；default/socket/64/fork
   四档 checks 只增不减、0 failed；SELECT+FILEMAP 组合档 `-Wall -Wextra` 零告警、
   0 failed。
2. **默认档 OFD 冲突闭环（两次独立 open 得到两个 OFD）**：同一路径 open 两次；
   第一把 `F_OFD_SETLK` 写锁 `[0,10)` 回 0；第二把与 `[0,10)` 相交的写锁回 `-EAGAIN`；
   不相交的回 0；两把读锁互不冲突；一读一写相交回 `-EAGAIN`；解锁后冲突方成功。
3. **同 OFD 不冲突且共享一把锁**：`dup`/`dup3`/`F_DUPFD` 副本与源是同一 OFD；源加
   `F_OFD_SETLK` 写锁 `[0,10)` 后副本对同一区间再加（含改成读锁/写锁）都回 0
   （替换同一把锁，不当作冲突）；副本 `F_OFD_SETLK` 解锁后源视角也无锁（另一个
   独立 OFD 可立即加锁）；表内不因同 OFD 重复占格。
4. **OFD 锁与 POSIX 锁互相冲突（同一进程也一样）**：
   - 同进程先持 POSIX 写锁，再对同区间下 `F_OFD_SETLK`（无论同一 fd 还是另一个
     独立 open 的 fd）→ `-EAGAIN`；POSIX 解锁后成功；
   - 反向：同进程持 OFD 写锁后，POSIX `F_SETLK` 同区间 → `-EAGAIN`；POSIX
     `F_GETLK` 能看到这把 OFD 锁并按锁表回填 `l_pid`（创建者任务号）；
   - `F_OFD_GETLK` 也能看到 POSIX 锁并回填其 `l_pid`。
5. **`F_OFD_GETLK` 回填与 `-EINVAL` 判序**：无冲突只把 `l_type` 改 `F_UNLCK`、其余
   四字段不动；有冲突回填 `l_type`/`l_whence=SEEK_SET`/`l_start`/`l_len`/`l_pid`；
   输入 `l_pid != 0` 时 `F_OFD_GETLK`/`F_OFD_SETLK`/`F_OFD_SETLKW` 都回 `-EINVAL`；
   输入 `F_UNLCK` 给 `F_OFD_GETLK` 回 `-EINVAL`；`l_pid == 0` 正常。
6. **参数与对象面**：坏 `l_type`(>2)/坏 `l_whence`(>2)/负长度/未符号扩展的高 32 位
   → `-EINVAL`；`uaddr == 0` 或读失败 → `-EFAULT`；管道/memfd/控制台本体 → `-EINVAL`；
   坏 fd → `-EBADF`；`SEEK_CUR` 基准取共享 OFD 的 `off`、`SEEK_END` 取 `size`。
7. **UNLCK 切片只切自己身份**：OFD 写锁 `[1000,2010)` 经 `F_OFD_SETLK`+`F_UNLCK`
   `[1000,1005)` 后剩 `[1005,2010)`（另一独立 OFD 的 `F_OFD_GETLK` 回填起点 1005）；
   砍尾、砍头、中间开洞劈成两条；另一 OFD 的相邻/重叠锁不受本 OFD 解锁影响。
8. **8 格容量与原子性**：用 OFD 锁（或 POSIX+OFD 混合）填满 8 格，第 9 把（非重叠）
   回 `-ENOLCK`；覆盖旧锁/解锁后能再装；满表时不能完成「劈裂 + 新锁」所需格数时回
   `-ENOLCK` 且原锁区间原样完整（不半截修改）。
9. **释放语义（核心差异）**：
   - 持 OFD 锁的 fd 有 dup 副本：关掉一个副本，锁仍在（另一个独立 OFD 的
     `F_OFD_SETLK` 仍 `-EAGAIN`）；关掉最后一个引用副本后锁释放（独立 OFD 可加锁）；
   - 同进程另开同一路径的**其它** fd 并 close：**不**释放已有的 OFD 锁（区别于
     POSIX 锁「关任意同路径 fd 即放」）；同一次 close 照旧释放该进程的 POSIX 锁；
   - 关闭其它路径的 fd 不影响本路径的 OFD 锁。
10. **进程槽重置与全量 reset**：default 档 `fresh(c)`（全量 reset）后所有 OFD 锁
    消失；重复「加锁 → close 最后引用 → 重新 open」不泄漏锁表格（反复 20 次仍
    能装满 8 格/正常加锁，不因残留锁回 `-ENOLCK`）。
11. **FORK 档双进程槽与 fork 继承**：父进程开 `/x` 并对 fd 加 OFD 写锁；fork 出的子
    进程继承同一 fd（共享 OFD）：子对同区间 `F_OFD_SETLK` 回 0（同 OFD 不冲突）且
    可经子副本解锁；子**另 open** `/x` 得到新 OFD，对该区间 `F_OFD_SETLK` 回
    `-EAGAIN`（跨进程冲突）；子退出/槽重置只还自己那份 OFD 引用，父仍持有锁；
    父关最后引用（或槽重置）后才释放。若宿主 fork 模拟脚手架的槽/任务映射不足以
    驱动子进程 fcntl，则至少在 FORK 档用两个进程槽（如任务 5/6 各绑一槽）完成
    「独立 open 的两个 OFD 跨进程冲突 + 关最后引用释放」，并在路线图如实记录覆盖范围。
12. **`F_OFD_SETLKW` 阻塞语义**：冲突且无重放能力（`arkrtos_port_svc_restart` 失败）
    → `-ENOSYS`（不睡、不登记）；有未屏蔽待处理信号 → `-EINTR`；能重放时登记
    `s_rslk_wait[]` 并挂起（返回 pending，参数留待重放）；解锁/关闭最后引用后
    `lx_rslk_wake` 叫醒重放方，重放这一轮拿到锁。
13. **既有语义不回归**：POSIX `F_GETLK`/`F_SETLK`/`F_SETLKW` 全部旧断言、`flock`、
    OFD 共享偏移/标志、T38 前全部宿主断言原样通过。
14. **子门禁（每批快速验证）**：四档宿主构建/用例全绿、SELECT+FILEMAP 组合档 0 failed
    与零告警、`linux_abi_gate` 14 passed、`warn_gate` 零告警、`icount_stack_gate`
    10 passed；全量 `ci_gate` 与覆盖率门禁按用户指示留长期目标收尾统一跑并回填。

### 2.2 反假绿（坏样本必须被判红）

1. 把 `F_OFD_*` 直接当 POSIX 锁走（owner 仍用进程槽 + 1）：判据 2 第二把锁回 0
   （同进程误判不冲突）、判据 9 误按同路径 close 放锁，红。
2. 按「fd 槽 / ofdi 槽」而不是 OFD 号记身份：判据 3 的 dup 副本与源互判冲突，红；
   或不同 OFD 撞号误判不冲突（判据 2 回 0），红。
3. OFD 锁与 POSIX 锁判成同一身份或互不查询：判据 4 一方看不到另一方的锁/不冲突，红。
4. `lx_rslk_release_path` 把 OFD 锁一并清掉：判据 9 关闭同路径另一个 fd 就把 OFD 锁
   放了，红。
5. `lx_rslk_release_owner` 把 OFD 锁一并清掉：判据 11 子进程槽重置把父共享 OFD 的锁
   清掉，红。
6. OFD 锁挂在任意 fd 关闭而不是 `refs == 0`：判据 9 先关一个 dup 副本锁就丢了，红；
   或 `refs == 0` 不放锁：判据 9 最后副本关闭后新 OFD 仍 `-EAGAIN`，红（锁泄漏）。
7. `F_OFD_*` 不校验输入 `l_pid != 0`：判据 5 未回 `-EINVAL`，红。
8. `F_OFD_GETLK` 回填 `l_pid = -1` 或不回填/回填错锁（非最小起始偏移）：判据 5 红。
9. 占表失败时半截修改（先切后查空位）：判据 8 满表劈裂失败后原锁残缺，红。
10. reset 不清 `s_rslk[]`（或 OFD 钩子被 reset 强清 `s_ofd[]` 绕过）：判据 10 反复
    加锁/关闭后锁表耗尽或残留锁挡路，红。
11. `F_OFD_SETLKW` 冲突直接回 `-EAGAIN` 或跳过 `-EINTR`/`-ENOSYS`/重放路径：判据 12 红。
12. `F_OFD_*` 对非文件对象（管道等）假装成功：判据 6 未回 `-EINVAL`，红。
