# T80：事件族语义欠账补全：epoll 事件位 / kcmp KCMP_EPOLL_TFD / inotify IN_ISDIR（选型与判据，起批前冻结）

日期：2026-12-18　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按路线图 §3.2 清理事件族剩余语义欠账三组：**epoll_ctl 事件位语义**（订正 `EPOLLEXCLUSIVE` 旧误定义 0x20000000→真值 0x10000000，补 `EPOLLWAKEUP` 接受/清位、EXCLUSIVE 合法位集与嵌套 epoll 拒绝、ADD/MOD 存 `EPOLLERR|EPOLLHUP`、MOD 对 exclusive watch 保持 `-EINVAL`、DEL 忽略事件位）；**kcmp `KCMP_EPOLL_TFD(7)` 真实现**（12 字节 slot、EFAULT/EBADF/EINVAL/ENOENT 判序、watch 表按 ofd 身份比出 0/1）；**inotify `IN_ISDIR` 补全**（目录 watch 的 self 事件带 ISDIR、rename 父事件对目录子项带 ISDIR，而 MOVE_SELF/DELETE_SELF/IGNORED 不带）。语义依据为 WSL2 Ubuntu 24.04（6.18.58.1-microsoft-standard-WSL2）探针实测 + Linux v6.12 `fs/eventpoll.c`、`kernel/kcmp.c` 源码复核；不造假、硬做不了的继续列边界。

## 1. 选型

### 1.1 逐条选型依据（WSL 6.18 探针实测 + Linux 源码复核）

**（一）epoll_ctl 事件位语义**

- 常量真值（WSL 探针打印）：`EPOLLPRI=0x2`、`EPOLLERR=0x8`、`EPOLLHUP=0x10`、`EPOLLRDHUP=0x2000`、**`EPOLLEXCLUSIVE=0x10000000`**、**`EPOLLWAKEUP=0x20000000`**、`EPOLLONESHOT=0x40000000`、`EPOLLET=0x80000000`。
- **旧误注订正**：本仓 `arkrtos_linux_abi.c` 的 `LX_EPOLLEXCLUSIVE` 旧定义为 `0x20000000u`，宿主测试 T60 宏 `T60_EPOLLEXCLUSIVE` 同样写成 `0x20000000u`——该值实际是 `EPOLLWAKEUP`。本批把生产常量订正为 `0x10000000u`、新增 `LX_EPOLLWAKEUP (0x20000000u)`，测试宏同步订正为 `0x10000000u`。T60 H 段已有断言（ADD 带 EXCLUSIVE|OUT 成功、MOD 带 EXCLUSIVE 被拒、wait 不外露该位）在常量订正后仍成立。
- v6.12 `fs/eventpoll.c`：`EPOLLINOUT_BITS=(EPOLLIN|EPOLLOUT)`（行 88-89）；`EPOLLEXCLUSIVE_OK_BITS=(EPOLLINOUT_BITS|EPOLLERR|EPOLLHUP|EPOLLWAKEUP|EPOLLET|EPOLLEXCLUSIVE)`（行 90-91）；`ep_take_care_of_epollwakeup()`（行 2228）在无 `CAP_BLOCK_SUSPEND` 时把 `events` 里的 `EPOLLWAKEUP` 清掉，且 WSL 非 root 探针正落在这个分支；`do_epoll_ctl()`（2252-2408）判序：ADD 且（目标本身是 epoll file 或 `events & ~EPOLLEXCLUSIVE_OK_BITS`）→ `-EINVAL`（在表查找与 loop 检查之前）；MOD 带 `EPOLLEXCLUSIVE` → `-EINVAL`；ADD 存 `events |= EPOLLERR|EPOLLHUP`；MOD 对旧项含 EXCLUSIVE 的 watch → `-EINVAL`；DEL 不检查事件位。
- WSL 探针实测（13 组 ADD + 对应 MOD + DEL + 嵌套 epoll）：
  - ADD `EPOLLEXCLUSIVE` → 0；随后 MOD（同事件或普通 `EPOLLIN`）→ `-EINVAL`；
  - ADD `EPOLLEXCLUSIVE|EPOLLONESHOT` → `-EINVAL`（ONESHOT 不在 OK_BITS）；ADD `EPOLLEXCLUSIVE|EPOLLET` / `EPOLLEXCLUSIVE|EPOLLIN` → 0，MOD → `-EINVAL`；
  - ADD `EPOLLWAKEUP` → 0，MOD → 0；ADD `EPOLLWAKEUP|EPOLLONESHOT` → 0；
  - ADD `EPOLLPRI` / `0x10000` / `0x02000000` / `0x08000000` / events=0 → 0（系统调用层除 EXCLUSIVE 组合外不逐位拒绝未知位）；ADD `0xdeadbeef` / `0xffffffff` → `-EINVAL`（带 EXCLUSIVE 位且越出 OK_BITS）；
  - ADD 嵌套 epoll fd 带 `EPOLLEXCLUSIVE|EPOLLIN` → `-EINVAL`；
  - MOD 普通 watch 带 `EPOLLEXCLUSIVE|EPOLLIN` → `-EINVAL`；MOD 带 `EPOLLWAKEUP|EPOLLIN` → 0；
  - DEL（含 `events=EPOLLEXCLUSIVE` 或 `NULL`）→ 0（忽略事件位）；DEL 后重新 ADD 普通事件 → 0。
- 本批只改共用核心 `lx_ep_apply`（syscall `epoll_ctl` 与 io_uring `EPOLL_CTL` 共用）；`lx_epoll_ctl` 既有判序（T37/T60 用例依赖）保持不动。

**（二）kcmp `KCMP_EPOLL_TFD(7)`**

- v6.12 `kernel/kcmp.c` `kcmp_epoll_target()` 与 `get_epoll_tfile_raw_ptr()`/`ep_find_tfd()`：`copy_from_user(&slot, uslot, 12)` 失败 → `-EFAULT`；`get_file_raw_ptr(task1, idx1)` 失败 → `-EBADF`；`fget_task(task2, slot.efd)` 失败 → `-EBADF`；epoll fd 非 epoll 文件 → `-EINVAL`；按 RB 树遍历 `ffd.fd == slot.tfd` 且 `toff == 0` 命中，否则每命中同 fd 项 `toff--`，找不到 → `-ENOENT`；最后与 `idx1` 指向的 file 比较（同 file 0、不同正非零）。
- `struct kcmp_epoll_slot { __u32 efd; __u32 tfd; __u32 toff; }`，12 字节，小端。
- WSL 探针实测：匹配成功（`idx1` 同 file / dup 同 ofd）→ 0；不同 fd 指向同一 epoll 已 watch 目标 → 1；`idx1=12345`/坏 fd → `-EBADF`；`idx2` 为 NULL → `-EFAULT`；`slot.efd` 坏 fd → `-EBADF`；`efd` 非 epoll → `-EINVAL`；`tfd` 未 watch / `toff` 不匹配 / `tfd==efd`（epoll 未 watch 自己）/ 被 watch 目标已关 → `-ENOENT`；`type=99` → `-EINVAL`。
- 本层身份模型：`s_fd[].ofd`（`uint16`，`lx_ofd_next` 单调跳过 0）是 fd 所指 open file description 号，dup 共享同一 ofd——与 `KCMP_FILE` 同口径；在 `lx_ep_item_t` 增 `uint16 ofd` 于 ADD 时从目标 fd 抄下，供 KCMP_EPOLL_TFD 比对（`s_ep[].item[].fd == tfd` 检索 watch 项，命中后比 `s_fd[idx1].ofd == item.ofd`）。

**（三）inotify `IN_ISDIR`**

- WSL 探针实测（`t80_ino_isdir.c`）：
  - 目录 watch 的 self 事件：`IN_OPEN|ISDIR`（0x40000020）、`IN_CLOSE_NOWRITE|ISDIR`（0x40000010）、`IN_ATTRIB|ISDIR`（0x40000004）；`IN_MOVE_SELF`（0x800）**不带 ISDIR**；`IN_DELETE_SELF`（0x400）**不带 ISDIR**；`IN_IGNORED`（0x8000）不带。
  - 父目录 watch 的子项：mkdir dir → `IN_CREATE|ISDIR`；rename dir → `IN_MOVED_FROM|ISDIR` + `IN_MOVED_TO|ISDIR`（同 cookie）；rmdir dir → `IN_DELETE|ISDIR`；chmod 子文件 → `IN_ATTRIB`（无 ISDIR）；rename 子文件 → `IN_MOVED_FROM`/`IN_MOVED_TO`（无 ISDIR）；unlink 文件 → `IN_DELETE`（无 ISDIR）。
- 本层实现：`lx_ino_w_t` 增 `uint8 isdir`，在 `inotify_add_watch` 成功路径用已有 `arkrtos_vfs_app_stat` 的 `mode` 记下（不新增 mock 副作用；替换已有 watch 时也按当前 stat 更新）；`IN_ONESHOT` 撤销、`rm_watch`、`hook_drop` 清 0。`lx_ino_hook_self` 对命中事件在 `w->isdir != 0` 且非 `IN_DELETE_SELF` 时补 `IN_ISDIR`；`lx_ino_hook_rename` 增 `isdir` 参数，对 MOVED_FROM/MOVED_TO 补 `IN_ISDIR`，MOVE_SELF 保持不带；`renameat_core`/`arm_rename` 在 rename 前用 `arkrtos_vfs_app_stat(opath)` 判定源对象是否目录传入。
- **T36 旧边界订正**：T36 文档/判据里「rename 不带 IN_ISDIR」的旧口径按 WSL 6.18 真语义订正为「目录子项的 rename 父事件带 IN_ISDIR，文件子项不带」；T36 G（文件 rename，mock `g_stat_mode=0`）既有断言不受影响。

### 1.2 诚实边界（本批不做，继续如实保留）

1. `CLOCK_REALTIME`/`gettimeofday` 无墙钟/RTC（沿用既有边界，本批不涉）。
2. `EPOLLPRI` 仅作为事件位被接受/保存，本层没有带外数据源可产生 `EPOLLPRI` 就绪。
3. 嵌套 epoll 只做「ADD 带 EXCLUSIVE 拒绝」的语义闸门，不实现内核的 loop 检查与嵌套 epoll 唤醒回调模型（`ep_scan_ready_list`/`wakeup` 递归）。
4. `EPOLLEXCLUSIVE` 只实现合法位集校验与「ADD 后 MOD 拒绝」语义，不做内核多 epoll 实例间互斥唤醒（本层唤醒是轮询式）。
5. `KCMP_EPOLL_TFD` 只允许两个 pid 都是自己（与既有 kcmp 同口径）；`kcmp_epoll_target` 的 `toff` 按 fd 顺序递减计数，本层 watch 表是无序数组，按数组顺序计同 fd 项（每个 fd 在一条 epoll 上只能有一条 watch，故与「按 RB 树顺序」在唯一条目下结果一致）。
6. `fanotify FAN_REPORT_MNT`/`ptrace` 跨空间请求/`io_uring` 无重放端口归一 `sock_me_ok` 等既有边界保持原样，本批不扩。

## 2. 判据（正向 + 反假绿）

1. **epoll 常量与事件位**：`LX_EPOLLEXCLUSIVE == 0x10000000u`、新增 `LX_EPOLLWAKEUP == 0x20000000u`；`T60_EPOLLEXCLUSIVE` 订正为 `0x10000000u`，T60 H 段原断言仍全过。
2. **epoll ADD/MOD/DEL 判序与副作用**：ADD `EXCLUSIVE|{ONESHOT,PRI}` 或越出 `EXCLUSIVE_OK_BITS` → `-EINVAL`；ADD `EXCLUSIVE|ET` / `EXCLUSIVE|IN` → 0 且 wait 正常；ADD `WAKEUP`/`WAKEUP|ONESHOT` → 0，MOD 不再带 EXCLUSIVE 位可正常改；嵌套 epoll fd ADD 带 EXCLUSIVE → `-EINVAL`、不带 → 0；MOD 带 EXCLUSIVE（含旧项无 EXCLUSIVE）→ `-EINVAL`；ADD 的 `EXCLUSIVE` watch 再 MOD（普通事件或 `WAKEUP`）→ `-EINVAL` 且原 watch 原样保留；DEL 忽略事件位（带 EXCLUSIVE/任意位仍 0），DEL 后可重新 ADD；ADD/MOD 存 `EPOLLERR|EPOLLHUP` 不改变 wait 输出（只输出实际就绪位）；EEXIST/ENOENT/ENOSPC 既有行为不变。
3. **kcmp KCMP_EPOLL_TFD(7)**：`type=7` 不再走 `-EINVAL`；slot 12 字节小端解析；`idx2==0` 或不可读 → `-EFAULT`；`idx1` 越界/坏 fd → `-EBADF`；`slot.efd` 坏 fd → `-EBADF`；`efd` 非 epoll → `-EINVAL`；`tfd` 未 watch / `toff` 不匹配 / `tfd==efd` → `-ENOENT`；成功时同一 ofd（同一 fd 或 dup）→ 0、不同 ofd → 1；`type=99` 仍 `-EINVAL`；`pid` 非自己仍 `-EPERM`；每条用例检查副作用/不变量（watch 表未被修改、fd 语义不变）。
4. **inotify IN_ISDIR**：目录 watch 的 OPEN/CLOSE_NOWRITE/ATTRIB（及成功读写触发的 ACCESS/MODIFY 类 self 事件）带 `IN_ISDIR`；`IN_MOVE_SELF`/`IN_DELETE_SELF`/`IN_IGNORED` 不带；父目录 watch 下 mkdir/rename/rmdir 目录子项带 ISDIR，文件子项不带；rename 失败不发事件；替换 watch 后 `isdir` 随新 stat 更新。
5. **不造假与最小改动**：只改 `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` 与文档；不改 `tools/coverage_gate.py` 与基线、禁 `--update`、不删/注释未覆盖行；做不到的列 §1.2 边界；若既有 T36/T37/T60 断言因真语义订正而变红，按 WSL 实测订正并在本文 §4 记录，不放宽判定迁就实现。
6. **构建与门禁**：八档（default/socket/64/fork/combo/sigio/sigio_socket/sigio_64）宿主构建/运行 0 failed、0 告警（`-Wconversion` 等 warn_gate 选项全开）；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 全量零告警；`icount_stack_gate` 10 passed / 0 failed；`coverage_gate.py --jobs 8` 通过（基线 97.60 只升不降、未 `--update`）；13 档并集覆盖率重新采集并记录，任何新增未覆盖行给出可达用例或结构性证据（行号集合自检一致）。
7. **全量门禁**：`ci_gate.py --jobs 8 --timeout 2400` 与 T79 一致（预期 141 passed / 2 既有预期失败：`api-doc` 17 WIP stale、`imx6ul-linux` 既有 WIP 串口撕裂；读数变化如实记录）。
8. **文档与提交**：本判据文档（CRLF）+ `docs/README.md`/`docs/README.en.md` 索引（LF）+ 路线图与 `docs/已知限制.md` 回填；逐文件 `git add`（禁 `-A`/`.`，不碰 17 个用户 WIP、不 add `docs/api/Ark RTOS API参考.md`）；全部功能做完后统一跑门禁并汇报、一次提交推送 `origin master`，不逐批停。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：epoll 常量与 `lx_ep_apply` 事件位语义、`lx_ep_item_t.ofd` 与 `lx_kcmp` KCMP_EPOLL_TFD、inotify `w.isdir` 与 self/rename 钩子。
- `kernelsrc/tests/test_linux_abi_host.c`：T60 常量订正 + 新增 `t_t80` 及子函数（`t80_*`，按档位宏守卫，`main` 在 `t_t79(&c);` 之后接线）。
- 路线图 `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`、本判据文档 §4 回填。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现与测试落地

- **epoll**：`LX_EPOLLEXCLUSIVE` 订正为 `0x10000000u`，新增 `LX_EPOLLWAKEUP (0x20000000u)`、`LX_EPOLLINOUT_BITS`、`LX_EPOLLEXCLUSIVE_OK_BITS`；`lx_ep_apply` 按 WSL 6.18 实测判序重写：ADD 带 EXCLUSIVE 且越出 `EXCLUSIVE_OK_BITS` 或目标为 `LX_FD_EPOLL` → `-EINVAL`；ADD 存 `ev|ERR|HUP` 并把目标 fd 的 `ofd` 抄进 `lx_ep_item_t.ofd`；MOD 旧项已带 EXCLUSIVE 或参数带 EXCLUSIVE → `-EINVAL` 且原 watch 原样保留；非 DEL 事件清掉 `EPOLLWAKEUP` 位；DEL 忽略事件位并清 `used/events/data/ofd/et_last/disarmed`。
- **kcmp**：`LX_KCMP_EPOLL_TFD (7u)` 整块放在 `#if (ARKRTOS_USE_LINUX_SELECT == 1)` 内（非 SELECT 档 type=7 仍落既有 default → `-EINVAL`）；12 字节小端 slot 手拼；判序 `idx2==0`/copy 失败 → `-EFAULT`，`idx1` 越界/坏 fd → `-EBADF`，`slot.efd` 越界/坏 fd → `-EBADF`，非 epoll → `-EINVAL`，`oi` 越界/`s_ep[oi].used==0` 防御 → `-EBADF`，按 watch 表顺序对 `fd==tfd` 项做 `toff` 递减，找不到 → `-ENOENT`，命中后比 `s_fd[i1].ofd == item.ofd` 返回 0/1。
- **inotify**：`lx_ino_w_t` 增 `uint8 isdir`，`inotify_add_watch` 的替换与新建分支都用已有 `arkrtos_vfs_app_stat` 的 mode 写 isdir；`rm_watch`、ONESHOT 撤销、`hook_drop` 清 0；`lx_ino_hook_self` 对命中事件在 `w->isdir!=0` 且非 `DELETE_SELF` 时补 `IN_ISDIR`；`lx_ino_hook_rename(opath,npath,isdir)` 对父目录 `MOVED_FROM`/`MOVED_TO` 补 ISDIR，`MOVE_SELF` 不带；`lx_renameat_core` 与 `lx_arm_rename` 在 `#if (ARKRTOS_USE_LINUX_SELECT == 1)` 下先 `arkrtos_vfs_app_stat(opath)` 求 isdir、rename 成功后再发事件（失败不发），非 SELECT 档保留原 rename 路径且 `LX_INO_NOTE_RENAME` 为空宏。
- **测试**：`kernelsrc/tests/test_linux_abi_host.c` 订正 `T60_EPOLLEXCLUSIVE` 为 `0x10000000u`（T60 H 段原断言全过）；新增 `t80_epoll`/`t80_kcmp`/`t80_inotify`（辅助 `t80_ctl`/`t80_kcmp_raw`）与 `t_t80`，主体包在 `#if (ARKRTOS_USE_LINUX_SELECT == 1)` 内、`t_t80` 全档接线（非 SELECT 空体），`main` 在 `t_t79(&c);` 之后接线；未改 `tools/coverage_gate.py` 与基线、未 `--update`、未删/注释任何生产行。

### 4.2 统一门禁读数（2026-12-18）

- **八档宿主**（0 failed、0 告警，过滤既有 `ARKRTOS_IMAGE_SIGN_KEY` 重定义）：default 12356 / socket 18630 / 64 18072 / fork 13154 / combo 18805 / sigio 12356 / sigio_socket 18818 / sigio_64 18260 checks。
- **三门禁**：`tools/linux_abi_gate.py` 14 passed / 0 failed；`tools/warn_gate.py` 322 个宿主可编 TU 零告警；`tools/icount_stack_gate.py` 10 passed / 0 failed；`tools/coverage_gate.py --jobs 8` 83 个模块均不低于基线（`arkrtos_linux_abi` 各档 linuxabi 95.16% / linuxabiselect 97.15% / linuxabisocket 97.43% 等），基线 97.60 不变、未 `--update`。
- **13 档并集**重采：inst **20897**、ex **20472**、未覆盖 **425 行**、覆盖率 **97.966215%**（(20897-425)/20897）；较 T79（20812 / 20389 / 423 / 97.967519%）新增 85 行编入、83 行执行，未覆盖净增 2 行。
- **全量 `ci_gate.py --jobs 8 --timeout 2400`**：**141 passed / 2 failed / 0 skipped**，与 T79 一致（`api-doc` 因 17 个用户 WIP 使 `docs/api/Ark RTOS API参考.md` stale，预期失败不提交；`imx6ul-linux` 既有 WIP `arkrtos_log.c` 串口撕裂，按先例如实记录）；`linux-abi-host` 12356 checks 0 failed，`warn-clean`/`coverage-host`/`icount-stack`/`doc-index`/`single-address-source` 全过。

### 4.3 新增未覆盖行（2 行，逐行证据）

| 函数 | 行号 | 代码 | 源码不变式与调用点证据 |
|------|------|------|------------------------|
| `lx_kcmp` | 44154 | `return -LX_EBADF;` | KCMP_EPOLL_TFD 分支：`s_fd[fi].kind == LX_FD_EPOLL` 后取 `oi = s_fd[fi].pipe`；epoll fd 的 `pipe` 由 `lx_ep_alloc` 写入 `<LX_EP_MAX` 且 `used=1` 的槽，fd 存活期间该槽 used 恒非 0（close 同步清 kind，再打开是另一对象），故 `oi<0 \|\| oi>=LX_EP_MAX \|\| s_ep[oi].used==0` 为不变量防御，正常生命周期不可达（与 `lx_uring_exec` EPOLL_WAIT 同型防御）。 |
| `lx_arm_rename` | 15945 | `isdir = 1u;` | 位于 `#if (ARKRTOS_USE_LINUX_SELECT == 1)` 内；13 个 linuxabi 档中 ARM 档（linuxabiarm / linuxabiarmfilemap）不定义 `ARKRTOS_USE_LINUX_SELECT`（默认 0），定义 SELECT 的档不定义 `ARKRTOS_LINUX_ABI_ARM_EABI`，属档位宏互斥行（ARM+SELECT 组合才会编进，13 档并集内不执行）。 |

> 自洽校验：13 档并集未覆盖 425 行 = T79 §4.2 的 423 行按当前源码平移一一对应（difflib 对齐校验 423/423，无不匹配、无漏项）+ 上表 2 行；覆盖率 = (20897 - 425) / 20897 = 97.966215%。

### 4.4 与 WSL 6.18 的差异与订正记录

- **`KCMP_EPOLL_TFD` 的 fd 0..2**：WSL 上 `idx1=0`（标准输入是合法 fd）对已 watch 项返回 1；本层 fd 0..2 不在 `lx_fd_find` 表，`idx1=0` 返回 `-EBADF`（沿用标准流无槽边界，如实记录、不伪造 0/1）。`toff` 按 watch 数组顺序递减（唯一 fd 下与 RB 树顺序一致，见 §1.2 第 5 条），其余判序/返回码与探针一致。
- **常量与旧边界订正**：`LX_EPOLLEXCLUSIVE`/`T60_EPOLLEXCLUSIVE` 旧值 `0x20000000` 订正为真值 `0x10000000`（`0x20000000` 是 `EPOLLWAKEUP`），T60 H 段原断言按新真值全过；T36 旧边界「rename 事件不带 IN_ISDIR」订正为「目录子项的父事件带 ISDIR，文件子项不带，`MOVE_SELF`/`DELETE_SELF`/`IGNORED` 不带」。
- **测试订正（不放宽判定）**：① 辅助函数与用例同名 `t80_kcmp` 冲突 → 辅助改名 `t80_kcmp_raw`；② inotify 事件名字段按 4 字节对齐（`sub`→4、`sub2`→5→8），目录 rename 三条事件实为 20+24+16=60 字节、`MOVE_SELF` 在偏移 44；③ K12 原先 `idx1=efd` 命中同一 ofd 返回 0，改为 `idx1=ep`（不同 ofd）断言真实返回 1。
