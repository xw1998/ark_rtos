# T29：landlock 三号（create_ruleset/add_rule/restrict_self）受限真实现（选型与判据，起批前冻结）

> 用途：先把「这一批改哪几个号、改成什么样、怎么算过」钉死，再动手写代码。
> 判据冻结后不许因为跑出来不好看而放宽；读数出来之后只允许往上提基线。

## 1. 选型：为什么是 landlock 三号(444/445/446)

号表 353 个 `LX_SYS_*` 全定义；T28 把 `perf_event_open(241)` 做成受限真实现之后，
表态表 `s_lx_unsup` 还剩 **30 行**（`-EPERM`/`-ENOSYS`）。这一批不是补号，是
**在「仍回错误码的那 30 条」里挑出唯一「非特权 + 本层机制已经够 + 能做成真实现
而不是表态」的那一族**。

先把剩下 30 条逐类过一遍，说明为什么绝大多数只能保持表态、而 `landlock_*` 是例外：

| 类别 | 号 | 为什么保持表态 / 为什么能做 |
|------|----|------------------------------|
| 特权/系统管理（14 号，当前 `-EPERM`） | `umount2`(39)/`mount`(40)/`pivot_root`(41)/`chroot`(51)/`vhangup`(58)/`acct`(89)/`kexec_load`(104)/`init_module`(105)/`delete_module`(106)/`reboot`(142)/`swapon`(224)/`swapoff`(225)/`finit_module`(273)/`kexec_file_load`(294) | Linux 这 14 个号**第一条就是能力检查**（`may_mount()`/`capable(CAP_SYS_MODULE/CAP_SYS_BOOT/CAP_SYS_ADMIN/CAP_SYS_ACCT/CAP_SYS_TTY_CONFIG)`）。本层 `capget` 全 0、`capset` 不可授予 → 能力检查必败 → `-EPERM` **就是正确答复**，不是「没做」。硬做成成功＝凭空提权＝造假。 |
| 缺进程停止/单步机器（`-ENOSYS`） | `ptrace`(117) | 需要「进程停止/继续/单步」与「跨地址空间读写」这套机器；本层没有。**注意：ptrace 在 Linux 里永远编进内核（`kernel/sys_ni.c` 没有 ptrace 条目，不存在 `CONFIG_PTRACE=n` 回 `-ENOSYS` 这回事，T30 已订正此前的错误说法），所以本层回 `-ENOSYS` 是「本层能力缺口」，不是 Linux 的同义答复。** |
| 缺常驻 FS 通知源（`-ENOSYS`） | `fanotify_init`(262)/`fanotify_mark`(263) | 需要 fsnotify 事件源；本层只有 inotify 的**登记面**、没有真实事件回灌通路。同上回 `-ENOSYS`。 |
| 缺缺页上呼通路（`-ENOSYS`） | `userfaultfd`(282) | 需要「用户态缺页中断回调」这条通路；本层没有。回 `-ENOSYS`。 |
| 架构 ni / 失效号（`-ENOSYS`） | `nfsservctl`(42)/`arch_specific_syscall`(244) | asm-generic 里就是 `sys_ni_syscall`，`-ENOSYS` 与 Linux 一致。 |
| 架构未编（LoongArch 无 `ARCH_HAS_PKEYS`，`-ENOSYS`） | `pkey_mprotect`(288)/`pkey_alloc`(289)/`pkey_free`(290) | LoongArch `arch/loongarch/Kconfig` 无 `ARCH_HAS_PKEYS`，三号落回 `sys_ni_syscall`。回 `-ENOSYS`。 |
| 条件编译关闭（`ARKRTOS_USE_PAGING_SHM!=1`，`-ENOSYS`） | `shmget`(194)/`shmctl`(195)/`shmat`(196)/`shmdt`(197) | 开档（`ARKRTOS_USE_PAGING_SHM==1`）时已在 T20–T22 做成真实现；关档时 `-ENOSYS` 是「子系统未编」的诚实答复。不改。 |
| **非特权自沙箱（可做受限真实现）** | **`landlock_create_ruleset`(444)/`landlock_add_rule`(445)/`landlock_restrict_self`(446)** | **landlock 天生就是为非特权进程设计的自沙箱**：create/add/restrict 三号的语义**不需要任何 capability**、不要求 root。本层已有 VFS open 路径（`lx_open_core`）、每进程结构（`lx_proc_t`）、seccomp 那套「per-proc 状态 + fork 继承 + exec 保留 + reset 清池」的现成范式 → 可以做成**受限真实现**：真正兑现「restrict 后对未覆盖路径的 open 被拒」，兑现不了的面（NET_PORT/REFER/TRUNCATE/IOCTL_DEV 等）如实 `-EINVAL`/不支持，绝不返回「装上了但不管用」的假成功。 |

**结论**：`landlock_*` 三号是剩下 30 条里**唯一**满足「Linux 第一判不是能力门 +
本层已有兑现它的底层机制」的一族。它和 T24 seccomp 是同一类东西——都是「让进程
对自己上锁」的非特权安全机制——所以直接照抄 seccomp 已经验证过的范式（每进程状态、
fork 继承、exec 保留、reset 清池、`lx_open_core` 入口拦截）。这一批选它，做成
**受限真实现**：真能兑现的语义全兑现，兑现不了的如实拒绝。

### 1.1 诚实边界（先说清楚不做什么，全部进 §3.2 与本文 §3）

1. **只拦 Linux ABI 的 open 入口**：执法点只在 `lx_open_core`（`open`/`openat`/
   `openat2`/`open_tree` 最终都汇到这里）。不做 IOCTL/mknod/unlink/rename/mmap 等
   其它路径的拦截——本层这些入口要么不存在、要么不走用户可控路径判定，硬拦就是装样子。
2. **只支持 `LANDLOCK_RULE_PATH_BENEATH`(1) 一种规则**：`LANDLOCK_RULE_NET_PORT`(2)
   及未知 rule_type → `-EINVAL`（不静默忽略）。
3. **handled_access_fs 只支持两位**：`LANDLOCK_ACCESS_FS_READ_FILE`(1<<2)、
   `LANDLOCK_ACCESS_FS_WRITE_FILE`(1<<1)。其余位（EXECUTE/READ_DIR/REMOVE_DIR/
   REMOVE_FILE/MAKE_*/REFER/TRUNCATE/IOCTL_DEV）**在 handled 里出现即 `-EINVAL`**
   （不静默丢掉用户设的位，也不假装支持）。allowed_access 同理，只能是 handled 的子集。
4. **ABI 版本号取 1**：`landlock_create_ruleset(NULL, 0, LANDLOCK_CREATE_RULESET_VERSION)`
   返回 `1`。这与本层只兑现 v1 的 READ_FILE/WRITE_FILE 面相自洽——声称了更高版本
   就得兑现 REFER/TRUNCATE/IOCTL_DEV，那是假的。userspace 探测到 v1 就只会用它认得
   的那两位。
5. **权限请求按 accmode 求**：`O_RDONLY`→READ_FILE；`O_WRONLY`→WRITE_FILE；
   `O_RDWR`→READ_FILE|WRITE_FILE。本层文件卷只读（写 open 先撞 `-EROFS`），所以
   WRITE_FILE 面在只读卷上通常先在 landlock 之前就被 `-EROFS` 挡住——这是正确顺序，
   landlock 只在能走到「存在且可写打开」的路径上才起作用。
6. **path-beneath 判前缀须落在分隔符上**：目录 `d` 覆盖路径 `p` 当且仅当
   `p == d` 或 `p` 以 `d + "/"` 开头。`/a` **不**覆盖 `/ab`（前缀必须断在 `/`），
   避免「兄弟目录被吞」的越权放行。
7. **对象类 fd 不跨 fork 复制**：landlock ruleset fd 是对象类 fd（kind ≥ `LX_FD_EVENTFD`），
   本层对象类 fd 一律不进子进程 fd 表（与 memfd/pidfd/perf 一致）。**但限制本身随
   fork 继承**——`restrict_self` 已把层快照进进程，子进程拿到的限制语义不变（这才是
   关键）；只是子进程手里没有那个 ruleset fd 而已。
8. **不可撤销**：`restrict_self` 只会**叠加**层，没有「解锁」接口（Linux 同义）：
   一旦上锁，本进程及其后 fork 出的子进程都受该层约束，直到进程退出/换镜像 reset。

### 1.2 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`
  - 常量块：`LX_LL_*`（`LANDLOCK_CREATE_RULESET_VERSION`/`LANDLOCK_RULE_PATH_BENEATH`/
    `LANDLOCK_ACCESS_FS_READ_FILE`/`WRITE_FILE`/本层支持的 handled 掩码）。
  - 新 fd 种类 `LX_FD_LANDLOCK`（接在 `LX_FD_PERF=19` 之后 = 20）。
  - 对象池 `s_ll[LX_LL_MAX]` + 结构 `lx_ll_ruleset_t`（`used/refs/handled/n_rules/
    rules[]`）；reset 清理（仿 `s_perf[]`）。
  - `lx_obj_inc`/`lx_obj_dec` 新增 `case LX_FD_LANDLOCK`。
  - 号宏 `LX_SYS_LANDLOCK_CREATE_RULESET(444)/ADD_RULE(445)/RESTRICT_SELF(446)`
    （已有，@561–563）；分发表新增三个 `case`。
  - `s_lx_unsup[]` 删 `{444u,-LX_ENOSYS}`/`{445u,...}`/`{446u,...}` 三行（30→27）。
  - `lx_open_core()`：stat 成功、分配 fd 之前插入 `lx_ll_check(path, need_acc)`。
  - `lx_proc_fork_child()`：复制父的 `ll_n`/`ll_idx[]`。
  - `arkrtos_linux_abi_reset()`：清 `s_ll[]`。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t29`，main 里调用。
- `tools/linux_abi_gate.py`：号表/表态对账自动跟随（删三行表态后仍须 14 passed）。

## 2. 判据（起批前冻结，逐条可机械判定）

编号 C1–C14。「过」的定义是：`tools/linux_abi_gate.py`、`tools/coverage_gate.py`
与全量 `ci_gate` 全绿，且 §2.2 的坏样本全部被判红。

### 2.1 正向判据

- **C1 版本查询**：`create_ruleset(NULL, 0, LANDLOCK_CREATE_RULESET_VERSION)` 返回
  **正数 1**；此路径**不分配 fd**（fd 表无变化）。`flags` 含 VERSION 但 `attr != NULL`
  或 `size != 0` → `-EINVAL`。
- **C2 create 正常**：`flags` 仅允许 0（其它位 → `-EINVAL`）；`attr` 非空且 `size >= 8`，
  拷贝 `u64 handled_access_fs`；`size > 8` 且尾部字节非 0 → `-E2BIG`；`handled == 0`
  → `-EINVAL`；`handled & ~(READ_FILE|WRITE_FILE)` 非 0 → `-EINVAL`；成功返回**非负
  fd**（kind `LX_FD_LANDLOCK`），对象池满 → `-ENFILE`。
- **C3 add_rule 入参**：`fd` 非 landlock → `-EBADF`；`rule_type != PATH_BENEATH(1)`
  → `-EINVAL`；`rule_attr == NULL` 或 `size < 12` → `-EINVAL`；`size > 12` 且尾部非 0
  → `-E2BIG`；按 12B（packed：`u64 allowed_access` + `s32 parent_fd`）拷入。
- **C4 add_rule 校验**：`allowed_access == 0` → `-EINVAL`；`allowed & ~handled` 非 0
  → `-EINVAL`（含本层不支持位同样 `-EINVAL`，因 handled 已是支持子集）；`parent_fd`
  不是有效打开的 fd → `-EBADF`，是打开的文件但非目录 → `-ENOTDIR`；同一目录已有规则
  → `allowed` 按位或合并（不重复占槽）。
- **C5 add_rule 容量**：每 ruleset 最多 `LX_LL_RULE_MAX` 条目录规则，满 → `-ENOMEM`。
- **C6 restrict_self**：`fd` 非 landlock → `-EBADF`；`flags != 0` → `-EINVAL`；
  no_new_privs 前置恒满足（`PR_GET_NO_NEW_PRIVS` 恒回 1，见 `lx_prctl`）→ 不阻拦；
  成功把该 ruleset 快照进当前进程（层列表追加 + 对象 `refs++`），返回 `0`；多次
  restrict 只叠加。
- **C7 执法-open**：对 `lx_open_core` 目标，按 flags 求请求权（`O_RDONLY`→READ_FILE；
  `O_WRONLY`→WRITE_FILE；`O_RDWR`→READ|WRITE）。对每个活动层，若「handled 命中请求权」
  且「没有任何一条 path-beneath 规则覆盖该路径含该位」→ 该层拒绝；任一活动层拒绝即
  `-EACCES`（在分配 fd 之前拒，fd 表不变）。
- **C8 前缀覆盖**：见 §1.1-6。`p == d` 或 `p` 以 `d + "/"` 开头才算覆盖；`/a` 不覆盖 `/ab`。
- **C9 无限制放行**：进程无活动层 → 全放行、零成本（不影响既有用例）。
- **C10 fd 生命周期与引用**：`dup(landlock_fd)` 共享同一 ruleset（`refs+1`），关其一
  不影响；fd 全关但该 ruleset 已被某进程 restrict 时对象仍存活（层持 refs）；仅当 fd
  引用与层引用都归零才回收槽。
- **C11 fork 继承**：`lx_proc_fork_child` 复制父 `ll_n`/`ll_idx[]` → 子进程继承限制；
  landlock fd 本身不复制（§1.1-7），但限制已生效。
- **C12 exec 保留**：`execve` 不调 `lx_proc_zero`、不清进程状态 → 层列表自然保留
  （Linux 同义：landlock 限制跨 exec 持续）。
- **C13 reset 清池**：`arkrtos_linux_abi_reset()` 清 `s_ll[]`（对象与规则全零）；进程槽
  被 `lx_proc_zero` 重置时 `ll_n = 0`。
- **C14 卸载面**：对非 landlock fd 发 `add_rule`/`restrict_self` → `-EBADF`；对 landlock
  fd 的 `read`/`write` → 如实 `-EBADF`/`-EINVAL`（不支持读写，非假成功）。

### 2.2 反假绿（坏样本必须被判红）

- **B1 谎报版本**：版本查询返回 0 或负数 → 判红（须 > 0）。
- **B2 假执法**：restrict 后对**未覆盖**路径 open 仍成功 → 判红。
- **B3 过度执法**：规则目录**内**的路径也被 `-EACCES` → 判红。
- **B4 前缀越界**：`/ab` 被 `/a` 规则拦（前缀没断在 `/`）→ 判红（应仍放行）。
- **B5 静默忽略**：`handled` 含不支持位却返回 fd（未 `-EINVAL`）→ 判红。
- **B6 跨进程污染**：A 进程 restrict 后，无关进程 / fork 前就已存在的兄弟进程也被限
  → 判红（须按进程隔离；fork 后子继承是正确行为，不在此列）。

## 3. 实现要点（边界照 §1.1，不改判据）

- 常量：`LX_LL_CREATE_VERSION (1u)`、`LX_LL_RULE_PATH_BENEATH (1)`、
  `LX_LL_FS_READ_FILE (1u<<2)`、`LX_LL_FS_WRITE_FILE (1u<<1)`、
  `LX_LL_FS_SUPPORTED (READ|WRITE)`；ABI 版本 `LX_LL_ABI_VERSION (1u)`。
- 结构：`lx_ll_rule_t { char dir[LX_PATH_MAX]; uint32 allowed; }`；
  `lx_ll_ruleset_t { used; refs; uint32 handled; uint8 n_rules; lx_ll_rule_t rules[LX_LL_RULE_MAX]; }`；
  `static lx_ll_ruleset_t s_ll[LX_LL_MAX];`。
- 进程侧：`lx_proc_t` 加 `uint8 ll_n; uint8 ll_idx[LX_LL_LAYER_MAX];`（层列表按槽号引用规则集）。
- fd 种类 `LX_FD_LANDLOCK=20`；`lx_obj_inc`/`dec` 加分支（refs 归零回收）。
- 三 syscall 实现函数 + 分发 `case`；从 `s_lx_unsup[]` 删三行（30→27）。
- 执法：`lx_ll_check(const char *path, uint32 need)` 遍历 `s_proc[].ll_idx[]`；无层直接 0。
  覆盖判定 `lx_ll_covered(dir, path)` 用「相等 或 前缀+`/`」。命中层若无规则覆盖含该位
  → 返回 `-EACCES`。
- `lx_open_core` 在 `arkrtos_vfs_app_stat` 成功之后、fd 分配之前调
  `lx_ll_check(path, need_acc)`，非 0 直接返回。
- fork：`lx_proc_fork_child` 复制 `ll_n/ll_idx[]`（与 seccomp 字段同处）。
- reset：在 `s_perf[]` 清理之后清 `s_ll[]`。
- **可裁剪**：整族落在一个模块 `arkrtos_linux_abi.c` 内，模块本身即裁剪单位；不新增
  Kconfig（与 T24 seccomp / T26–T28 同一模式，不引入新的编译开关风险）。

## 4. 交付物与门禁

- `kernelsrc/src/arkrtos_linux_abi.c`：landlock 三号受限真实现 + fd/池/执法/fork/reset。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t29` 覆盖 C1–C14 正反向 + B1–B6。
- `tools/coverage_gate.py`：`arkrtos_linux_abi` 行覆盖并集 **≥97.60%（不 `--update`）**。
- `tools/linux_abi_gate.py`：14 passed（号表/表态对账；删三行表态后仍对得上）。
- `tools/ci_gate.py`：全量 **143 passed / 0 failed / 0 skipped**。
- `docs/`：本文 + 路线图 §3/§3.2/§4 更新 + `docs/README.md`/`README.en.md` 两处索引。

## 5. 本批不做（保持表态，理由见 §1 表）

特权族 14 号（`-EPERM` 是能力检查的正确答复）、`ptrace`/`fanotify_*`/`userfaultfd`
（缺子系统，`-ENOSYS`）、`pkey_*`/`nfsservctl`/`arch_specific_syscall`（架构 ni /
未编，`-ENOSYS`）、关档下的 `shm*`（`-ENOSYS`）；landlock 的 NET_PORT 规则、除
READ_FILE/WRITE_FILE 外的 access 位、v1 以上的 ABI 面（`-EINVAL`）。
