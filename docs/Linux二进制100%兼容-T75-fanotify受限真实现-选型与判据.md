# T75：fanotify 受限真实现：fanotify_init(300) / fanotify_mark(301) / 组 fd 事件队列（选型与判据，起批前冻结）

日期：2026-12-17　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T31 的 fanotify 只做参数判序：`fanotify_init` 通过校验后恒 `-ENOSYS`，`fanotify_mark` 对合法组 fd 恒 `-EINVAL`，未建组、未挂 mark、无事件队列。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t75_probe1.c`～`t75_probe9.c` 实测，一次性补齐
受限真实现（八档全编入）：`fanotify_init` 精确 8 步判序并建组 fd（`FAN_FID`/`DIR_FID`/`NAME`/`TARGET_FID` 组），`fanotify_mark`
精确判序并维护每组件 4 槽 mark 表，事件源钩子按 INO 同款路径钩子在 open/close/read/unlink/rmdir/mkdir/rename/truncate/
attr/memfd 写处产出 `fanotify_event_metadata`(24B) + FID(28B)/DFID_NAME/DFID_NAME+TARGET_FID 信息，支持同对象同 pid 连续合并、
8 槽事件队列、小缓冲读 `-EINVAL` 不消费、阻塞/非阻塞、poll/select 就绪与溢出合成事件，并如实写明边界：
`FAN_REPORT_MNT`、`MOUNT`/`FILESYSTEM` mark 等恒 `-EPERM`/`-ENOSYS`，rename 后 handle 随路径变化、无 atime 等。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，无任何 capability；`t75_probe1.c`～`t75_probe9.c`，完整输出保存于 `t75_probe_all.log`）：

| 用例 | WSL 6.18 实测 | 本层现状（T74） | 本批判定 |
|------|---------------|------------------|---------|
| `fanotify_init(flags, event_f_flags)` 判序 | ① `flags & ADMIN(0x21FC)`（CONTENT 0x4｜PRE_CONTENT 0x8｜UNLIMITED_QUEUE 0x10｜UNLIMITED_MARKS 0x20｜ENABLE_AUDIT 0x40｜REPORT_PIDFD 0x80｜REPORT_TID 0x100｜REPORT_FD_ERROR 0x2000）→ `-EPERM`；② `(flags & 0x7E00)==0`（无 FID/DIR_FID/NAME/TARGET/MNT 任一位，含 `flags=0/0x1/0x2/0x8000/0x40000/0x80000000`）→ `-EPERM`；③ `flags & ~WHITELIST(0x5E03)`（CLOEXEC｜NONBLOCK｜FID 0x200｜DIR_FID 0x400｜NAME 0x800｜TARGET 0x1000｜MNT 0x4000）→ `-EINVAL`；④ `(flags & MNT) && (flags & 0x1E00)` → `-EINVAL`；⑤ `(flags & NAME) && !(flags & DIR_FID)` → `-EINVAL`；⑥ `(flags & TARGET) && ((flags & (FID｜DIR_FID｜NAME)) != (FID｜DIR_FID｜NAME))` → `-EINVAL`；⑦ event_f_flags：`(event_f_flags & ~0x1C9C03)!=0 ｜｜ (event_f_flags & 3)==3` → `-EINVAL`（`0x8000` 接受，`0x2000/0x4000/0x10000/0x20000` 拒绝）；flags 校验全部先于 event_f_flags 校验 | T31：仅判序，通过后恒 `-ENOSYS`；`LX_FAN_ADMIN_INIT_FLAGS=0x1BC` 少了 ENABLE_AUDIT(0x40) 与 FD_ERROR(0x2000) | **同：改 `LX_FAN_ADMIN_INIT_FLAGS=0x21FC`，按 ①～⑦ 精确判序；合法组合 `0x200/0x400/0x600/0xC00/0xE00/0x1E00` 及可附带 `0x1｜0x2` 建组 fd** |
| `fanotify_init(0x4000/0x4001/0x4002)` | WSL 建 fd；无 mount ns / attach-detach 事件源 | `-ENOSYS`（边界） | **保留 `-ENOSYS`（FAN_REPORT_MNT 合法到达判序后本层判 `-ENOSYS`，记为边界）** |
| 建组 fd 行为 | `F_GETFL = O_RDWR(0x2) ｜ (FAN_NONBLOCK?O_NONBLOCK(0x800):0)`；`F_GETFD` 由 FAN_CLOEXEC 决定（0x1 或 0）；`lseek(fd,0,SEEK_CUR)=0`；`write(fd,"x",1)` → `-EINVAL`；非阻塞空队列 `read` → `-EAGAIN` | T31 无 fd | **同：`lx_fd_install(LX_FD_FANOTIFY(21), oi, O_RDWR ｜ (FAN_NONBLOCK?O_NONBLOCK:0))`，按 `FAN_CLOEXEC` 设 cloexec；write → `-EINVAL`；空队列非阻塞 read → `-EAGAIN`** |
| `fanotify_mark(fd, flags, mask, dirfd, pathname)` 判序 | 先参数校验（flags 越界 `0x800`→EINVAL；`ADD｜REMOVE` 同置→EINVAL；必须含 ADD/REMOVE/FLUSH 之一；`MOUNT｜FILESYSTEM` 同置→EINVAL；`IGNORE｜IGNORED_MASK` 同置→EINVAL；mask=0/未知位 0x80000/`FAN_Q_OVERFLOW(0x4000)`/perm 事件 `0x10000/0x20000/0x40000` 在 CLASS_NOTIF 组→EINVAL）→ 再 fd（`fd=-1` 坏 mask/flags 先 EINVAL；否则 `-EBADF`；`fd=0..2` 或合法非 fanotify fd → `-EINVAL`）→ FLUSH 忽略路径（`FLUSH`+任意路径含不存在 → 0；`FLUSH｜ONLYDIR` → EINVAL）→ 路径解析（空串/不存在 → ENOENT）→ `ONLYDIR` 非目录 → ENOTDIR | T31：无组对象，坏 fd `-EBADF`、`fd<=2` 与其他合法 fd `-EINVAL`，合法 group 恒 `-EINVAL` | **同：按该判序实现；flags 合法掩码 `0x7FF`；`MOUNT`/`FILESYSTEM`（合法组合）→ `-EPERM`；`REMOVE` 目标 mark 不存在（或路径不存在）→ `-ENOENT`；支持 dirfd 相对路径（坏 dirfd `999` → `-EBADF`）；重复 `ADD` 同路径用新 mask 替换（非并集）** |
| mark 表与标志 | `IGNORED_MASK`/`IGNORE` 单独 → 0，真实忽略：命中事件 `& ~ignored_mask`（probe8：ADD｜IGNORED_MASK + `FAN_OPEN` 后 open 无事件）；`EVICTABLE` 在已有 mark 上加 → `-EEXIST`（probe5）；合法 mark 事件位：ACCESS 0x1、MODIFY 0x2、ATTRIB 0x4、CLOSE_WRITE 0x8、CLOSE_NOWRITE 0x10、OPEN 0x20、MOVED_FROM 0x40、MOVED_TO 0x80、CREATE 0x100、DELETE 0x200、DELETE_SELF 0x400、MOVE_SELF 0x800、OPEN_EXEC 0x1000、EVENT_ON_CHILD 0x08000000、RENAME 0x10000000、ONDIR 0x40000000 | 无 mark 表 | **同：每组件 4 槽 mark 表 `marks[4]`（满 `-ENOSPC`），存 path/mask/ignored_mask/flags/isdir；flags 合法掩码 `0x7FF`（ADD 0x1｜REMOVE 0x2｜DONT_FOLLOW 0x4｜ONLYDIR 0x8｜MOUNT 0x10｜IGNORED_MASK 0x20｜IGNORED_SURV_MODIFY 0x40｜FLUSH 0x80｜FILESYSTEM 0x100｜EVICTABLE 0x200｜IGNORE 0x400）；`EVICTABLE` 在已有 mark 上 → `-EEXIST`** |
| 事件 metadata 布局 | `struct fanotify_event_metadata` **24B**（LP64）：`event_len u32@0、vers u8@4(=3)、reserved u8@5、metadata_len u16@6(=24)、mask u64@8、fd s32@16(=-1 FAN_NOFD)、pid s32@20(当前 pid)` | 无 | **同：24B 逐字段按此布局（小端，8/8/4/4 对齐），`vers=3`、`metadata_len=24`、`fd=-1`、`pid=` 当前 pid** |
| FID 信息 | type=1，**28B**：`hdr{u8 info_type=1,u8 pad=0,u16 len=28}` + `fsid[8]` + `file_handle{handle_bytes u32=8, handle_type s32=1, f_handle[8]}`；`FID(0x200)` 与 `DIR_FID-only(0x400)` 组均发 type=1（probe5 实测 DIR_FID-only 也是 type=1） | 无 | **同：fixed 8B fsid + 路径 FNV-1a 64-bit 作 handle；`fid_mode` 仅 FID 或 DIR_FID-only 组 → type=1（边界：rename 后 handle 随路径变）** |
| DFID_NAME 信息 | type=2，可变长：`hdr{2,0,len}` + `fsid[8]` + `file_handle(16B)` + name（NUL 补齐到 4 字节对齐），`len=28+round_up(namelen+1,4)`（name "." 或 "c2" → 32B）；DFID_NAME 组（含 DIR_FID｜NAME 0xC00）：普通文件/子对象事件 → handle=父目录、name=basename；被 mark 目录自身事件 → handle=该目录自身、name="." | 无 | **同：含 `DIR_FID｜NAME` 的组 → 自身事件 name="."，child 事件 handle=父目录、name=basename，NUL 补齐 4 字节对齐** |
| TARGET_FID 信息 | `TARGET_FID(0x1000)` 组（0x1E00）：先 type=2(DFID_NAME) 再 type=1(target FID)，总 `len=24+32+28=84` | 无 | **同：TARGET 组追加一条 type=1 目标自身 FID** |
| rename 事件 | DFID_NAME 目录 mark 带 `FAN_RENAME(0x10000000)`：一次 rename 产生 3 条排队事件：① `len=88 mask=0x10000000`，含 info type=10(OLD_DFID_NAME) len=32 + type=12(NEW_DFID_NAME) len=32；② `len=56 mask=0x40` name=老 basename；③ `len=56 mask=0x80` name=新 basename（probe6） | 无 | **同：DFID_NAME 组带 FAN_RENAME 时发 OLD_DFID_NAME(type=10)+NEW_DFID_NAME(type=12) 合并事件（len=88，mask 0x10000000）与 MOVED_FROM/MOVED_TO（老/新 basename）；最大事件 size `24+2*(28+64)=208` → `LX_FAN_EV_MAX=224`** |
| 目录/child 规则 | 目录对象事件 mask 追加 `FAN_ONDIR(0x40000000)`（open dir → 0x40000020）；child 事件不带 ONDIR；mark 无 ONDIR 时目录事件不报；child 事件仅当目录 mark 带 `FAN_EVENT_ON_CHILD(0x08000000)` 才报 | 无 | **同：按此匹配；rank 命中位 `mask & mark.mask & ~mark.ignored_mask`** |
| 合并 | 同一对象（同 info 字节）且同 pid 的连续排队事件合并为一条（mask OR）：probe2 一条 0x3a；probe5 create+open child → 0x120；open+close → 0x30 | 无 | **同：队尾同 info 字节 + 同 pid 直接 OR mask 合并** |
| read 行为 | 非空队列 `count < 首条 event_len` → `-EINVAL` 且不消费（probe6：10/4/0/30 对 52B 均 EINVAL，52 成功）；`count >= event_len` 可拷多条；空队列 + `O_NONBLOCK` → `-EAGAIN` | 无 | **同：首条装不下 `-EINVAL` 不消费；后续装不下停止；阻塞走 `lx_sig_pending_unblocked()`→`-EINTR`、`arkrtos_port_svc_restart`→`-EAGAIN`、`arkrtos_task_block_in_critical(LX_WAIT_SLICE_MS)`+`LX_RET_RETRY`** |
| poll/select | 队列非空 POLLIN（probe5：空 0 → 事件后 1 → drain 后 0） | 无 | **同：读就绪 `ev_cnt>0 ｜｜ overflow`，写就绪 0；AIO poll/revents 同 inotify** |
| 事件源 | open→OPEN；close→CLOSE_WRITE/CLOSE_NOWRITE；write/ftruncate/truncate/msync→MODIFY（truncate 同带 ATTRIB）；chmod/chown/utimensat→ATTRIB；mkdir→父 CREATE；unlink/rmdir→父 DELETE + 对象 DELETE_SELF；rename→MOVED_FROM/MOVED_TO(+FAN_RENAME 合并)；read(>0)→ACCESS（probe8：read 5 成功 → 一条 0x1，read 0 不发；本层无 atime，边界） | 无 | **同：在现有 `LX_INO_NOTE_*` 全部调用点并行加入无条件编入的 `LX_FAN_NOTE_*` 钩子（不改变 inotify 行为）；memfd 写成功后加 fanotify-only MODIFY 钩子（普通文件写本层恒 `-EROFS/-ENOSYS`）** |
| 溢出 | WSL 探针未触发（合并） | 无 | **本层 8 槽队列满时丢弃新事件并置 `overflow=1`；队列排空后下一次 read 先合成一条 metadata-only（24B，mask=FAN_Q_OVERFLOW 0x4000，fd=-1，pid=0）并清标记（边界）** |
| 槽位与档位 | — | 无组对象 | **`LX_FD_FANOTIFY(21)`；`LX_FAN_MAX 2` 组池、`LX_FAN_MARK_MAX 4`、`LX_FAN_EVQ_MAX 8`、`LX_FAN_EV_MAX 224`、`LX_PATH_MAX 64`；八档全编入（不挂 SELECT/SOCKET 守卫，probe 计数不变）；静态 RAM ≈ 2×(4×~80B+8×224B) ≈ 4.5KB；0 告警** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只做 fanotify 受限真实现，八档全编入（无 SELECT/SOCKET 守卫、不挂 probe 计数变化）；保留 `FAN_REPORT_MNT`（合法判序后）`-ENOSYS`；不做 mount ns / attach-detach 事件源。
2. 权限事件类 `FAN_CLASS_CONTENT(0x4)`/`FAN_CLASS_PRE_CONTENT(0x8)`、`FAN_UNLIMITED_QUEUE(0x10)`、`FAN_UNLIMITED_MARKS(0x20)`、`FAN_ENABLE_AUDIT(0x40)`、`FAN_REPORT_PIDFD(0x80)`、`FAN_REPORT_TID(0x100)`、`FAN_REPORT_FD_ERROR(0x2000)` 恒 `-EPERM`（需 CAP_SYS_ADMIN，本层无 capability 模型）；`FAN_REPORT_PIDFD` 等不实现。
3. `fanotify_mark` 的 `FAN_MARK_MOUNT(0x10)`/`FAN_MARK_FILESYSTEM(0x100)`（合法组合）恒 `-EPERM`；`FAN_MARK_EVICTABLE(0x200)` 在已有 mark 上加 → `-EEXIST`（未实现 evict 语义）。
4. 组池 `LX_FAN_MAX=2`（满 `-ENFILE`）、每组件 mark 表 4 槽（满 `-ENOSPC`）、事件队列 8 槽（满丢新事件 + `overflow=1`，排空后读先合成一条 metadata-only 24B `FAN_Q_OVERFLOW 0x4000`、`fd=-1`、`pid=0` 并清标记）；`LX_PATH_MAX=64` 路径定长。
5. 事件 handle 为固定 8B fsid + 路径 FNV-1a 64-bit；rename 后 handle 随新路径变化，不维护持久 inode 身份；无真实 fsid。
6. 无 atime 机制：`FAN_ACCESS` 在 read 成功 >0 时发出（含 readv 路径同款钩子点），read 0 不发；`FAN_OPEN_EXEC` 不产生事件（本层无 exec 可观察钩子），但 mark 校验放行该位。
7. 普通文件写路径本层恒 `-EROFS/-ENOSYS`，无 MODIFY 事件；`FAN_MODIFY` 仅由 memfd 写成功、truncate/ftruncate、msync 钩子发出。
8. `FAN_MARK_IGNORED_SURV_MODIFY(0x40)` 接受并存入 flags，不实现“修改后 ignore 标记保留”语义；`FAN_MARK_DONT_FOLLOW(0x4)` 接受但不区分软链。
9. `write(fanotify_fd, ...)` 恒 `-EINVAL`（无权限响应通路）；`lseek` 不特别处理（走通用 fd 路径返回 0/SEEK_CUR 0）；fd 不可 dup 共享同一组对象（`lx_obj_inc/dec` 维护 refs，fork 不复制对象类 fd）。
10. 事件 pid 取分派同源：THREAD 档 `lx_tgid_of_current()`，否则 `arkrtos_current_task_id`；合并只打同 info 字节且同 pid 的队尾事件（不合并中间不同对象的事件）。
11. 溢出合成事件语义与 WSL 探针未触发的 Linux 行为存在实现差（WSL 探针因合并未触发溢出），以本层队列满丢弃 + 标记合成口径为准。
12. 目录事件按 `FAN_ONDIR` 放行、child 事件按 `FAN_EVENT_ON_CHILD` 放行；mark 无 EVENT_ON_CHILD 时子对象事件不报；`FAN_RENAME` 仅在 DFID_NAME 组产生 OLD_DFID_NAME+NEW_DFID_NAME（len=88）合并事件，不具备 FAN_RENAME 的组退回 MOVED_FROM/MOVED_TO。
13. 全量 `ci_gate.py` 的 `api-doc` 因 17 个用户 WIP 文件注释预期 stale 失败；A7 档既有 `arkrtos_log.c` WIP 无锁串口行撕裂若出现按既有先例如实记录，本批不改 WIP 文件。
14. 宿主用例覆盖上述全部正向与反假绿判据；不回归面：T30/T31 旧 fanotify 断言按新行为订正，T31 其它判序与 T36 inotify 行为不变。
15. 本批按用户指示**全部功能做完后统一测试**（实现 + 宿主用例 + 覆盖率补测 + 八档构建 + 三门禁 + A7 + 全量 `ci_gate.py --jobs 8`，门禁串行），一次性回填文档并逐文件 `git add` 提交推送；覆盖率基线 97.60 只升不降、不改阈值、禁 `--update`；不碰 17 个用户 WIP 文件，不 add `docs/api/Ark RTOS_API参考.md`；`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 保持纯 CRLF，`docs/README.md`/`docs/README.en.md`/`docs/已知限制.md` 保持纯 LF，本判据文档纯 CRLF。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t75` 经 `call(c, T_NR_fanotify_init / T_NR_fanotify_mark)` 与 read/write/poll/open/close/mkdir/unlink/rename/truncate/chmod/utimensat 假 VFS 入口断言，八档全编入全档执行真路径）：
1. init 判序矩阵：`flags & ADMIN(0x21FC)`（含 0x4/0x8/0x10/0x20/0x40/0x80/0x100/0x2000 各位）→ `-EPERM`；无 report 位（`0/0x1/0x2/0x8000/0x40000/0x80000000`）→ `-EPERM`；带 FID 的未知位（`0x8200/0xC000`）→ `-EINVAL`；`MNT` 与 FID 族（`0x4200/0x4400/0x4600/0x4800/0x5000`）→ `-EINVAL`；`NAME && !DIR_FID`（`0x800/0xA00`）→ `-EINVAL`；`TARGET` 缺组合（`0x1000/0x1200/0x1C00`）→ `-EINVAL`；`0x1E00` 合法；`(0x800,0x40)` → `-EINVAL`、`(0,0x4)` → `-EPERM`（flags 先于 evf）；evf `0x1C9C03` 内接受、`0x8000` 接受、`0x2000/0x4000/0x10000/0x20000` 与 accmode 3（`0x1C1C03` 或 evf 低 2 位 = 3）→ `-EINVAL`；合法 `0x200/0x400/0x600/0xC00/0xE00/0x1E00` 及 `0x1｜0x2` 附加建 fd；`0x4000/0x4001/0x4002` → `-ENOSYS`。
2. 建组 fd 行为：`F_GETFL == O_RDWR ｜ (NONBLOCK?O_NONBLOCK:0)`；`F_GETFD` 随 `FAN_CLOEXEC` 为 0x1/0；`lseek(fd,0,SEEK_CUR)==0`；`write(fd)` → `-EINVAL`；空队列非阻塞 read → `-EAGAIN`；组池满（第 3 组）→ `-ENFILE`。
3. mark 判序矩阵：flags `0x800` → `-EINVAL`；`ADD｜REMOVE` → `-EINVAL`；无 ADD/REMOVE/FLUSH → `-EINVAL`；`MOUNT｜FILESYSTEM` 同置 → `-EINVAL`；`IGNORE｜IGNORED_MASK` → `-EINVAL`；mask=0/未知位 `0x80000`/`FAN_Q_OVERFLOW 0x4000`/perm 位 `0x10000/0x20000/0x40000` → `-EINVAL`；坏 fd `-1` 带坏 mask → 先 `-EINVAL`，否则 `-EBADF`；`fd=0..2`/非 fanotify fd → `-EINVAL`；`FLUSH` + 任意路径（含不存在）→ 0、`FLUSH｜ONLYDIR` → `-EINVAL`；路径不存在 → `-ENOENT`；`ONLYDIR` 非目录 → `-ENOTDIR`；`MOUNT`/`FILESYSTEM` 合法组合 → `-EPERM`；坏 dirfd 999 → `-EBADF`。
4. mark 表：`ADD` 建 mark；重复 `ADD` 同路径替换 mask（非并集）；`REMOVE` 目标不存在 → `-ENOENT`；第 5 槽 → `-ENOSPC`；`IGNORED_MASK`/`IGNORE` 单独 → 0 且命中事件 `& ~ignored_mask`（open 后无事件）；`EVICTABLE` 在已有 mark 上 → `-EEXIST`；mark 满/清空后 FLUSH 清本组全部 mark。
5. 事件 metadata：FID 组（0x200）与 DIR_FID-only（0x400）open 普通文件 → 24B metadata（`vers==3、metadata_len==24、mask==0x20、fd==-1、pid==当前`）+ type=1 FID（28B，`handle_bytes==8、handle_type==1`），`event_len==52`；DFID_NAME 组（0xC00）普通文件 → type=2（handle=父目录、name=basename、4 字节 NUL 补齐，平文件 `len=32`，`event_len==56`）；被 mark 目录自身 open → type=2 handle=该目录、name="."；目录对象事件 mask 带 `FAN_ONDIR(0x40000000)`（`0x40000020`），无 ONDIR mark 不报；child 事件仅 mark 带 `FAN_EVENT_ON_CHILD` 才报；TARGET 组（0x1E00）→ 先 type=2 再 type=1，`event_len==84`。
6. 事件源：open→OPEN；close→CLOSE_WRITE/CLOSE_NOWRITE；mkdir→父 CREATE；unlink/rmdir→父 DELETE + 对象 DELETE_SELF；rename→MOVED_FROM/MOVED_TO（+带 ON_CHILD 父 mark 的 child 事件）；truncate/ftruncate→MODIFY｜ATTRIB；chmod/chown/utimensat→ATTRIB；memfd 写→MODIFY；read(>0)→ACCESS（read 0 不发）。
7. rename 事件：DFID_NAME 目录 mark 带 FAN_RENAME 时发 ①`len==88 mask==0x10000000` 含 type=10(len=32)+type=12(len=32) ②`len==56 mask==0x40` name=老 basename ③`len==56 mask==0x80` name=新 basename；不带 FAN_RENAME 时仅 ②③。
8. 合并与队列：同 info 同 pid 连续事件合并为一条（mask OR，如 create+open → 0x120）；中间隔不同对象不合并；队列 8 槽满丢新事件并置 overflow，排空后下一次 read 合成 24B `mask==0x4000 fd==-1 pid==0` 并清标记。
9. read/阻塞/溢出：`count < 首条 event_len` → `-EINVAL` 且不消费（0/4/10/30 对 52/56B 事件均 EINVAL，够长成功）；`count >= event_len` 可拷多条；空队列非阻塞 `-EAGAIN`；阻塞读信号挂起 → `-EINTR`，重试/重启 `-EAGAIN`/`LX_RET_RETRY`；overflow 合成事件耗尽后仍阻塞/`-EAGAIN`。
10. poll/select/AIO：队列空 poll=0，事件后 POLLIN，drain 后 0；overflow 置位时读就绪；写就绪 0；AIO poll 对 fanotify fd 同 inotify 语义。
11. 生命周期与不回归：`lx_obj_inc/dec` 对 LX_FD_FANOTIFY 维护 refs（refs==0 清整组 marks/ev/overflow）；close 后 fd `-EBADF`；fork 不复制对象类 fd；`arkrtos_linux_abi_reset` 清组池；T31 旧断言订正后全绿；T36 inotify 行为不变；八档 0 告警。
12. 反假绿——不得假成功：init 必须真建组对象可被 mark；mark 必须真存表（重复 ADD 替换、REMOVE 后无事件）；事件必须真由 open/close/mkdir/unlink/rename/truncate/attr/read/memfd 写钩子产出带真实路径 handle/basename 的 metadata，不得恒回空/固定值；read 必须真从队头按字节拷贝并消费。
13. 反假绿——错误面不得缺：`-EPERM`/`-EINVAL`/`-ENOSYS`/`-ENOENT`/`-EBADF`/`-ENOTDIR`/`-ENOSPC`/`-ENFILE`/`-EEXIST`/`-EAGAIN`/`-EINTR`/`-EFAULT` 与 §1.2 判序与资源边界一致；表满（组 2 槽/组池 2/mark 4 槽/队列 8 槽）必须真实报错或溢出。
14. 反假绿——不得引入告警：八档 0 failed；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 全量零告警；`icount_stack_gate` 10 passed / 0 failed；`tools/qemu_a7_linux_gate.py` 结果如实记录。
15. 反假绿——覆盖率与范围：全量 `ci_gate.py --jobs 8 --timeout 2400` 须 0 failed、`coverage_gate` ≥97.60（禁 `--update`、不改阈值）、`doc-index` 通过（`api-doc` 因用户 WIP 注释预期 stale 失败，如实说明）；不改系统调用号表、不碰 17 个用户 WIP 文件；`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 保持纯 CRLF，`docs/README.md`/`docs/README.en.md`/`docs/已知限制.md` 保持纯 LF，本判据文档纯 CRLF。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_FAN_ADMIN_INIT_FLAGS` 改 `0x21FC`、`LX_FAN_MARK_*`/`LX_FAN_VALID_MASK` 常量与 `LX_FD_FANOTIFY(21)`、`LX_FAN_MAX=2`/`LX_FAN_MARK_MAX=4`/`LX_FAN_EVQ_MAX=8`/`LX_FAN_EV_MAX=224`；`lx_fan_t/lx_fan_mark_t` 组对象池 `s_fan[]`；`lx_fanotify_init` 真实现（8 步判序 + 建 fd + 组池满 `-ENFILE`）；`lx_fanotify_mark` 真实现（参数/flags/mask/fd/FLUSH/路径/ONLYDIR/MOUNT-FILESYSTEM EPERM/ADD-REMOVE/EVICTABLE）；`lx_fan_hook_self/parent/drop/rename` 与 `LX_FAN_NOTE_*` 宏（无条件编入）及全部 `LX_INO_NOTE_*` 调用点并行挂钩 + memfd 写 MODIFY 钩子；事件拼接（metadata 24B + FID 28B / DFID_NAME / TARGET_FID / OLD+NEW DFID_NAME）与合并/溢出；`lx_fan_read`（非阻塞/阻塞重试/小缓冲 `-EINVAL` 不消费/多事件/overflow 合成）；`lx_obj_inc/dec`、read/write/select/aio/reset/dup/fork 分派分支。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t75`（含 `t_t75cov` 如需）与 main 接线；旧 T31 fanotify 断言订正。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
