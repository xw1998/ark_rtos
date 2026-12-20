# T36：inotify 事件源（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T3 的 `inotify_init1`/`inotify_add_watch`/`inotify_rm_watch` 只登记 watch，`read` 永远没有事件
（`lx_sel_rd_ready` 对 `LX_FD_INOTIFY` 写死 0，注释「没有事件源：永不就绪」），`add_watch` 也只认
事件位、其余 flag 位一律被 `mask & LX_IN_ALL_EVENTS` 吞掉。本批在 `arkrtos_linux_abi.c` 层内把
事件源接上：所有会读文件、开闭文件、改文件系统/元数据的 Linux-ABI 入口在**成功点**向路径匹配的
watch 排队事件；`read` 按 Linux `struct inotify_event` 布局（16B 头 + 对齐到 4 的名字）整条出队；
`epoll`/`poll`/`select` 就绪随队列变化；`add_watch` 按 Linux `ALL_INOTIFY_BITS` 判序补齐
`IN_ONLYDIR`/`IN_DONT_FOLLOW`/`IN_EXCL_UNLINK`/`IN_MASK_CREATE`/`IN_MASK_ADD`/`IN_ONESHOT` 与
未知位 `-EINVAL`。实现全部自洽在 ABI 层，不动 VFS、不动用户 WIP 文件。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（判据永远是 §2 那些条，这张表只排期）

| 候选 | 现状 | 本批判定 | 理由（对着内核源码） |
|------|------|---------|----------------------|
| inotify 事件队列与出队 | `lx_ino_t` 只有 `w[4]`，无队列；`lx_ino_read` 无事件可读，非阻塞恒 `-EAGAIN`、阻塞恒重放 | **改（受限真实现）** | `fs/notify/inotify/inotify_user.c`：`read()` 按 `queue_events()`/`copy_event_to_user()` 逐条拷贝 `struct inotify_event`（`int wd; u32 mask; u32 cookie; u32 len; char name[]`，name 按 `sizeof(struct inotify_event)` 4 字节对齐）；队列空时非阻塞 `-EAGAIN`、阻塞睡眠。本层队列容量 8 条、名字 ≤31 字节（对齐后 ≤32），队列满按 §1.2 第 8 条丢新事件并在队尾标一条 `IN_Q_OVERFLOW`（`wd=-1`） |
| 事件源：路径事件钩子 | 所有文件系统变更入口都不发事件 | **改（受限真实现）** | 在 `arkrtos_linux_abi.c` 内所有 VFS/文件读写入口的**成功返回点**挂钩：`openat/openat2`（`IN_OPEN`）、`read/readv`/`pread64/preadv/preadv2`（`IN_ACCESS`）、`close`（`IN_CLOSE_WRITE`/`IN_CLOSE_NOWRITE`）、`unlinkat`/`unlink`/`rmdir`（父目录 `IN_DELETE`[+`IN_ISDIR`]、自身 `IN_DELETE_SELF`、随后 `IN_IGNORED` 并撤销 watch）、`mkdirat`/`mkdir`（父目录 `IN_CREATE\|IN_ISDIR`）、`renameat`/`renameat2`/`rename`（双父目录 `IN_MOVED_FROM`/`IN_MOVED_TO` 同 cookie + 自身 `IN_MOVE_SELF` 且 watch 路径跟随）、`truncate`/`ftruncate`（`IN_MODIFY\|IN_ATTRIB`）、`chmod`/`chown` 各族（`IN_ATTRIB`）、`utimensat`（`IN_ATTRIB`，`UTIME_OMIT` 不发）、`filemap_sync` 写回成功（`IN_MODIFY`）。失败路径（`rc<0`）一个事件都不发 |
| `add_watch` 的 flag 判序 | `mask & LX_IN_ALL_EVENTS == 0 → mask = LX_IN_ALL_EVENTS`，其余位被静默吞掉；同路径复用直接覆盖 mask | **改（受限真实现）** | `fs/notify/inotify/inotify_user.c` `inotify_add_watch()`：`mask & ~ALL_INOTIFY_BITS → -EINVAL`；`IN_MASK_CREATE \| IN_MASK_ADD → -EINVAL`；`IN_ONLYDIR` 且非目录 → `-ENOTDIR`；已有 watch 且 `IN_MASK_CREATE` → `-EEXIST`；已有 watch 且 `IN_MASK_ADD` → 旧 mask 或上新事件位；否则替换；存 mask 时去掉 `IN_MASK_ADD`/`IN_MASK_CREATE` 控制位，`IN_ONESHOT` 记进 watch（首条事件投递后撤销并发 `IN_IGNORED`） |
| 就绪语义 | `lx_sel_rd_ready` 对 `LX_FD_INOTIFY` 恒 0 | **改（随批接通）** | `epoll`/`poll`/`select` 的读就绪＝该 inotify 对象 `ev_cnt > 0`（水平触发，同 T3 其它对象）；写就绪仍 0 |
| 显式 `rm_watch` 的 `IN_IGNORED` | 旧断言：`rm_watch` 后 `read` 期待 `-EAGAIN` | **不做（保旧断言）** | 内核 `rm_watch` 会经 `fsnotify_destroy_mark` 排一条 `IN_IGNORED`；但 T3 已冻结的宿主断言在 `rm_watch` 后要求 `-EAGAIN`，本批不改旧判据、不破旧测试；`IN_IGNORED` 只在 oneshot 自动撤销、unlink/rmdir 删除自身监视时发。**T91 订正**：改为显式 `rm_watch` 成功时也补排一条 `IN_IGNORED`（`wd` 为被撤 watch、`cookie=0`、`name=0`，失败不排），T3 旧断言已同步订正为读到 `IN_IGNORED` 后再读 `-EAGAIN`（见 [T91 判据](Linux二进制100%兼容-T91-§3.2剩余语义欠账收口IV-选型与判据.md) §1.2）。写入边界 |
| `open(O_CREAT)` 建文件 | 本层 open 不支持 `O_CREAT` 建文件（非文件写 `-EROFS`） | **不做（不可达）** | 没有建文件入口就不会有「open 创建」触发的 `IN_CREATE`；`IN_CREATE` 只来自 `mkdir`（带 `IN_ISDIR`）。写入边界 |
| 文件写路径 `write` | 普通文件写一律 `-EROFS`；FILEMAP 档只走映射写回 | **不做（不可达）** | 文件内容变更只有 `msync` 写回与 `truncate` 两条路，`IN_MODIFY` 即来自这两处（写回、改长度）；没有普通 `write` 成功路径可挂。写入边界 |
| 递归/子树监视与 fanotify | 无；fanotify 两号 T31 已按判序 `-EPERM`/`-EINVAL` | **不做** | inotify 本来不递归（父目录 watch 也只收直接子项事件）；fanotify 需要常驻文件系统通知源，留后 |
| 其余候选（memfd mmap、xattr 持久化、userfaultfd、ptrace、AF_INET control） | 现状见路线图 §3.2 | **不做（留后）** | memfd 不可 mmap 是容量/一致性整块欠账（需共享映射写回）；xattr 进程内表价值低；userfaultfd 缺缺页上呼通路；ptrace 缺跨任务寄存器/地址空间访问；AF_INET 无协议栈。均不在本批判定内 |
| 表态表 `s_lx_unsup[]` 25 条、其它已冻结批次 | — | **不动** | T30 已逐条核过 |

### 1.2 诚实边界（先说清楚不做什么）

1. **事件只在 Linux-ABI 层自身入口成功返回后发出**：只覆盖 §1.1 列出的入口；不是 VFS 内核级订阅，内核其它子系统（任务/端口内部直接调 VFS 的路径）不经这层钩子。
2. **无 `open(O_CREAT)` 建文件**：本层 open 不创建文件，故没有 open 路径的 `IN_CREATE`；`IN_CREATE` 只由 `mkdirat`/`mkdir` 发出并带 `IN_ISDIR`；没有 `IN_CLOSE_WRITE` 来自「新建并写入」组合，只来自以 `O_RDWR` 打开（FILEMAP 档 `wr=1`）的 fd 关闭。
3. **文件写只有两条路**：普通文件 `write` 恒 `-EROFS`；内容修改来自 FILEMAP 写回（`msync` → `filemap_sync` 成功写整文件时发 `IN_MODIFY`）与 `truncate`/`ftruncate`（发 `IN_MODIFY\|IN_ATTRIB`）。写回时 `n==0`（整段在 EOF 之后）不发事件。
4. **显式 `rm_watch` 不排队 `IN_IGNORED`**（保 T3 旧断言）；`IN_IGNORED` 只在 ① `IN_ONESHOT` 的 watch 命中第一条事件后自动撤销时、② `unlink`/`rmdir` 删掉被监视对象自身时发出（先 `IN_DELETE_SELF` 再 `IN_IGNORED`）。 **T91 订正**：显式 `rm_watch` 成功时也在清槽前补排一条 `IN_IGNORED`（`wd` 为被撤 watch、`cookie=0`、`name=0`；坏 fd/非 inotify/wd 越界/已删不排），T3 旧断言已同步订正（见 T91 判据文档 §1.2）。
5. **队列容量 8 条、名字 ≤31 字节**：`LX_INO_NAME_MAX=32`（含结尾 NUL，记录 `len` 为按 4 字节对齐后的长度，0 表示无名字）；`LX_INO_EVQ_MAX=8`。每条 watch 事件与跨 inotify 实例广播：同一个路径被多个 inotify 实例的 watch 命中时各自排队（当前 `LX_INO_MAX=1`）。
6. **队列满语义**：满时丢弃**新事件**；若队尾尚非 `IN_Q_OVERFLOW`，把队尾改写为 `{wd=-1, mask=IN_Q_OVERFLOW, cookie=0, len=0}` 并置 `overflow` 标记；标记为 1 期间后续事件一律丢弃；读到（取出）`IN_Q_OVERFLOW` 记录时清标记。不伪造被丢事件的内容。
7. **`read` 缓冲语义**：`want<16` 仍 `-EINVAL`（既有）；`ua==0` `-EFAULT`（既有）；**首条记录**装不下（头 16B + 名字）→ `-EINVAL` 且不消费；后续记录装不下即停并返回已拷贝字节数；`copy_to_user` 失败时，首条 → `-EFAULT` 不消费，后续 → 停止并返回已拷贝字节数（已消费记录不退回）。队列空保持既有：非阻塞 `-EAGAIN`、阻塞时间片重放/`-EINTR`。
8. **`add_watch` 判序冻结**（机械可判）：① fd 存在 `-EBADF`、非 inotify `-EINVAL`、对象槽失效 `-EBADF`；② 路径拷贝/相对路径解析出错按既有错码，路径不存在 `-ENOENT`；③ mask 含 `ALL_INOTIFY_BITS` 之外的位 → `-EINVAL`（允许位＝`IN_ALL_EVENTS(0xFFF)\|IN_UNMOUNT(0x2000)\|IN_Q_OVERFLOW(0x4000)\|IN_IGNORED(0x8000)\|IN_ONLYDIR\|IN_DONT_FOLLOW\|IN_EXCL_UNLINK\|IN_MASK_CREATE\|IN_MASK_ADD\|IN_ONESHOT`；`IN_ISDIR` 是输出位，不该出现在 add 的 mask 里 → `-EINVAL`）；④ `IN_MASK_CREATE\|IN_MASK_ADD` 同置 → `-EINVAL`；⑤ `IN_ONLYDIR` 且 stat 到的不是目录 → `-ENOTDIR`；⑥ 事件位全 0（仍按 T3 既有口径）取 `IN_ALL_EVENTS`（保旧测试）；⑦ 同路径已有 watch：`IN_MASK_CREATE` → `-EEXIST`；`IN_MASK_ADD` → `旧事件位 \| 新事件位`；否则替换事件位；`IN_ONESHOT` 按本次设置；否则新开 wd=i+1，池满 `-ENOSPC`。存进 watch 的 mask＝事件位（`IN_ALL_EVENTS` 内）＋可能的 `IN_ONESHOT`（`IN_MASK_ADD`/`IN_MASK_CREATE`/`IN_ONLYDIR`/`IN_DONT_FOLLOW`/`IN_EXCL_UNLINK` 不存）。
9. **`IN_DONT_FOLLOW`/`IN_EXCL_UNLINK`/`IN_UNMOUNT`**：本层没有 symlink / unlink-后仍打开 / 挂载卸载，接受这几位但不产生额外行为（如实边界，不是假装实现）。
10. **`rename` 事件不带 `IN_ISDIR`**：rename 成功路径不额外 stat 目标（避免给既有 mock 断言新增 `g_stat_path` 副作用），`IN_MOVED_FROM`/`IN_MOVED_TO` 只按父目录 watch 的事件位输出、不追加 `IN_ISDIR`；被移动对象自身 watch 的路径改为 `npath` 并发 `IN_MOVE_SELF`；不检查目标是否已有 watch（不产生目标旧 watch 的 `IN_DELETE_SELF`/`IN_IGNORED`，因为本层不 stat 目标也不建模覆盖）。
11. **读事件粒度**：`readv` 逐 iov 调 `lx_read_body`，同一路径可能按 iov 数发多条 `IN_ACCESS`；`pread64`/`preadv` 成功且读到 >0 字节才发 `IN_ACCESS`（0 字节读/EOF 不发）；`close` 对 `FILE` 且 `wr=1` 发 `IN_CLOSE_WRITE`，否则 `IN_CLOSE_NOWRITE`（目录句柄也是 `IN_CLOSE_NOWRITE`）；std 流别名槽（`dup2(file,0..2)`）关闭时同样按别名 fd 种类发。
12. **`utimensat` 的 `UTIME_OMIT` 不发 `IN_ATTRIB`**（只确认路径存在）；其余真正调用 `utimes` 成功才发。
13. **钩子不检查调用者权限/不看掩码以外位**：匹配公式＝`事件位 & watch.mask & IN_ALL_EVENTS`，命中才排队；`IN_Q_OVERFLOW`/`IN_IGNORED` 不受 watch mask 限制；`IN_ISDIR` 由事件源按操作类型追加（mkdir 恒带，unlinkat+AT_REMOVEDIR / rmdir 的父目录 `IN_DELETE` 带，rename 不带、见第 10 条）。
14. **阻塞 `read` 不会凭空醒**：事件只由本层系统调用同步产生；队列空时阻塞 `read` 仍走时间片重放，没有其它任务在单进程层造事件——这是既有单进程模型边界，不是假就绪。`epoll`/`poll`/`select` 就绪按队列非空判（`lx_sel_rd_ready`）。
15. **`IN_IGNORED` 事件自身不带 `IN_ONESHOT` 之外的名字**：队列记录固定 `wd/mask/cookie/len`，`IN_IGNORED` 的 `wd` 等于被撤销的 wd、`cookie=0`、`len=0`。

### 1.3 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`（CRLF-pure）：
  - 常量：`LX_IN_NONBLOCK`/`LX_IN_CLOEXEC`/`LX_IN_ALL_EVENTS` ~1188-1190（新加 `LX_IN_*` 事件位与 flag 位、`LX_INO_EVQ_MAX=8`、`LX_INO_NAME_MAX=32`、`LX_IN_ALLOW_BITS`）。
  - `lx_ino_w_t`/`lx_ino_t`/`s_ino` ~2160-2185（`lx_ino_t` 增事件队列字段：`lx_ino_ev_t ev[8]`、`ev_head`、`ev_cnt`、`overflow`；在其后声明 `lx_ino_hook_*` 原型与 `LX_INO_NOTE_*` 宏，非 SELECT 档宏为空）。
  - `lx_obj_dec` inotify 分支 ~2525（refs==0 时清队列字段）。
  - `lx_ino_read` ~3027（实现整条出队/缓冲语义/溢出标记）。
  - `lx_open_core` ~8629（成功装 fd 后 `LX_INO_NOTE_SELF(path, IN_OPEN)`）。
  - `lx_close` ~10240（释放前按 kind/wr 发 CLOSE_WRITE/CLOSE_NOWRITE；std 别名分支同）。
  - `lx_read_body` ~10788（文件循环结束后 `done>0` 发 `IN_ACCESS`）。
  - `lx_pread64` ~12880、`lx_preadv` ~16008（成功且 done/total>0 发 `IN_ACCESS`）。
  - `lx_unlinkat` ~13711 / `lx_arm_unlink` ~13808 / `lx_arm_rmdir` ~13844（成功后父 `IN_DELETE`[+ISDIR]、自身 `IN_DELETE_SELF`、`lx_ino_hook_drop` 发 `IN_IGNORED` 并清 watch）。
  - `lx_mkdirat` ~13745 / `lx_arm_mkdir` ~13826（成功后父 `IN_CREATE\|IN_ISDIR`）。
  - `lx_renameat` ~13770 / `lx_arm_rename` ~13862（成功后 `lx_ino_hook_rename`；`renameat2` ~17140 经 `lx_renameat` 自动覆盖）。
  - `lx_truncate` ~13888 / `lx_ftruncate` ~13907（文件分支成功后 `IN_MODIFY\|IN_ATTRIB`）。
  - `lx_chmod_apply` ~14155 / `lx_chown_apply` ~14229（成功后 `IN_ATTRIB`）。
  - `lx_utimensat` ~17242（两处 utimes 成功后 `IN_ATTRIB`，UTIME_OMIT 不发）。
  - `lx_filemap_sync` ~17452（`arkrtos_vfs_write_file` 成功后且 `n!=0` 发 `IN_MODIFY`）。
  - `lx_inotify_init1` ~22016（清零队列/overflow）、`lx_inotify_add_watch` ~22049（flag 判序）、`lx_ino_hook_*` 实现 ~22125 附近、`lx_inotify_rm_watch` ~22125（原「保持不排 `IN_IGNORED`」，**T91 订正**：校验通过后、清槽前 `lx_ino_ev_push(oi, wd, LX_IN_IGNORED, 0u, 0)` 补排一条 `IN_IGNORED`）。
  - `lx_sel_rd_ready` ~21042（`LX_FD_INOTIFY` → `ev_cnt>0`）。
  - `arkrtos_linux_abi_reset` ~35200+（确保清 `s_ino` 队列；随对象池清理）。
- `kernelsrc/tests/test_linux_abi_host.c`（CRLF-pure）：`t_t36()` 放在 `#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */` 之前、main 中 `t_t35(&c);` 后接 `t_t36(&c);`；常量/偏移沿用既有 `T_NR_*` 与 `T_*` 辅助；VFS mock 现有变量（`g_stat_rc`/`g_stat_mode`/`g_vfs_rc`/`g_file`/`g_file_len`）即可驱动。
- 判据文档：`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）§3 标题/读数、§3.1 E 行、§3.2 事件/多路复用行与新增 T36 行、§4 追加 T36 里程碑行、§7 百分比；`docs/README.md`/`docs/README.en.md`（LF-only）加 T36 索引行。

## 2. 判据（起批前冻结，逐条机械可判）

### 2.1 正向判据

1. **宿主用例全绿**：`test_linux_abi_host` 新档 `t_t36()` 内所有断言通过；旧断言原样通过；四档（default/socket/64/fork）checks 数只增不减、0 failed。
2. **事件读布局**：`inotify_init1(IN_NONBLOCK)` → `add_watch(fd, "/某文件", IN_ACCESS)` 得 wd=1；先 `read` 无事件回 `-EAGAIN`；对同一路径 `openat` 后 `read(fd, buf, 64)` 回 16 字节，按小端解出 `wd=1`、`mask=IN_OPEN`（若 watch mask 含 `IN_OPEN`）——事件头字段 `wd/mask/cookie/len` 偏移 0/4/8/12，无名字事件 `len=0`；再读一次回 `-EAGAIN`（事件已出队）。
3. **`add_watch` flag 判序**：
   - fd 不存在 → `-EBADF`；对管道 fd → `-EINVAL`；路径不存在 → `-ENOENT`；
   - 未知位（如 `0x20000000` 之外的 `0x00001000`? 注：0x1000 不在允许位，取一个明确未知位如 `0x00100000`）→ `-EINVAL`；`IN_ISDIR` 出现在 add mask → `-EINVAL`；
   - `IN_MASK_CREATE|IN_MASK_ADD` 同置 → `-EINVAL`；
   - `IN_ONLYDIR` 对文件 → `-ENOTDIR`，对目录（`g_stat_mode` 含 `ARKRTOS_VFS_S_IFDIR`）→ 成功；
   - `IN_MASK_CREATE` 对已存在 watch → `-EEXIST`（且不改变旧 mask）；`IN_MASK_CREATE` 对未存在路径 → 成功；
   - 同路径再加 `IN_MASK_ADD|IN_MODIFY` → 返回同一 wd、旧事件位或上新位；
   - 同路径不加 `IN_MASK_ADD` 再加 `IN_ATTRIB` → 返回同一 wd、mask 被替换（旧 `IN_MODIFY` 不再命中）；
   - watch 池满（`LX_INO_WATCH_MAX=4`，第 5 个不同路径）→ `-ENOSPC`。
4. **open/close 事件**：watch 文件含 `IN_OPEN|IN_CLOSE_NOWRITE|IN_CLOSE_WRITE`：`openat(O_RDONLY)` → `IN_OPEN`；`close` → `IN_CLOSE_NOWRITE`（`mask & IN_CLOSE_NOWRITE` 且不含 `IN_CLOSE_WRITE`）；FILEMAP 档以 `O_RDWR` 打开已有文件并 close → `IN_CLOSE_WRITE`（非 FILEMAP 档该 open 回 `-EROFS`，不发事件）；`openat` 失败（不存在路径）不产生事件。
5. **read/pread 的 `IN_ACCESS`**：watch 含 `IN_ACCESS`，`openat` 并 `read` 读到 >0 字节 → 一条 `IN_ACCESS`；`pread64` 读到 >0 → 一条 `IN_ACCESS`；`pread64` 读 0 字节/EOF → 不发；`readv` 两段非空 iov → 至少一条 `IN_ACCESS`（允许按 iov 多条，边界 11）。
6. **mkdir 的 `IN_CREATE|IN_ISDIR`**：watch 父目录含 `IN_CREATE`，`mkdirat` 成功 → 事件 `mask` 含 `IN_CREATE|IN_ISDIR`、`len>0`（对齐后名字长度）、名字区为 basename（含结尾 NUL、按 4 字节对齐）；`mkdirat` 失败不产生事件。
7. **unlink/rmdir 事件与 watch 撤销**：watch 父目录含 `IN_DELETE`、同实例另 watch 目标文件自身（含 `IN_DELETE_SELF|IN_IGNORED` 或任意）：`unlinkat` 成功 → 父目录一条 `IN_DELETE`（名字=basename，不带 `IN_ISDIR`），目标自身队列一条 `IN_DELETE_SELF` 紧接一条 `IN_IGNORED`（同 wd），且该 wd 之后不可用（`rm_watch` 它回 `-EINVAL`、对已删路径再 `read` 不再有该 watch 事件）；`rmdir`（`unlinkat` 带 `AT_REMOVEDIR` 或 ARM `rmdir`）→ 父目录 `IN_DELETE|IN_ISDIR`；`unlinkat` 失败（VFS 回错）不发任何事件且不撤销 watch。
8. **rename 事件**：watch 父目录（老路径父与新路径父可相同）含 `IN_MOVED_FROM|IN_MOVED_TO`，watch 被改名对象自身含 `IN_MOVE_SELF`：`renameat` 成功 → 老父目录一条 `IN_MOVED_FROM`（名字=老 basename）、新父目录一条 `IN_MOVED_TO`（名字=新 basename），两条 `cookie` 相同且非 0，事件不带 `IN_ISDIR`；自身收到 `IN_MOVE_SELF`；自身 watch 之后随新路径生效（往新路径 `open` 能触发该 watch 的 `IN_OPEN`，老路径不再触发）；`renameat2(flags=0)` 同；`renameat` 失败不发事件。
9. **元数据 `IN_ATTRIB` 与 truncate `IN_MODIFY`**：watch 含 `IN_ATTRIB`：`fchmodat`/`chmod`、`fchownat`/`fchown`、`utimensat`（非 `UTIME_OMIT`）成功各发一条 `IN_ATTRIB`；`utimensat` 的 `UTIME_OMIT` 只 stat 不发；`truncate`/`ftruncate`（文件分支）成功发 `IN_MODIFY|IN_ATTRIB`（watch 含 `IN_MODIFY` 时收到含两位的事件）；`ftruncate` 失败不发。
10. **FILEMAP 写回 `IN_MODIFY`**：FILEMAP 档，watch 文件含 `IN_MODIFY`，`mmap` 可写共享映射并改字节后 `msync` 成功 → 收到 `IN_MODIFY`。
11. **`IN_ONESHOT`**：watch 文件 `IN_ONESHOT|IN_OPEN`：open 后队列收到 `IN_OPEN` 紧接 `IN_IGNORED`（同 wd），watch 被撤销（之后 open 不再有事件，`rm_watch` 该 wd `-EINVAL`）。
12. **读缓冲边界**：`want<16` → `-EINVAL`；`ua==0` → `-EFAULT`；有一条名字事件（记录长度 >16）时用 `want=16` 读首条 → `-EINVAL` 且未消费（随后用大写缓冲仍能读到整条）；有两条事件时用刚好装下第一条的缓冲读 → 返回第一条长度、第二条仍在队（下次读到第二条）；用户缓冲环路径（`u_ptr` 有效区内放不下？按现有 mock `copy_to_user` 行为构造失败可选）——`u_ptr` 越窗地址读 → `-EFAULT` 且首条不消费。
13. **队列溢出**：先 `add_watch` 路径含 `IN_OPEN`，同一队列连续产生 >8 条事件（多次 open/close 且不读）：队列保持 8 条，其中队尾为 `wd=-1, mask=IN_Q_OVERFLOW, cookie=0, len=0`；读 8 条后队列空（下次 `-EAGAIN`）；读到 `IN_Q_OVERFLOW` 后新事件又能入队并读到；溢出期间不出现被丢事件的假内容。
14. **非目标路径不发事件**：watch `/a`，对 `/b` 做 open/mkdir/unlink/truncate/chmod 均不产生队列事件（`read` `-EAGAIN`）；watch 父目录 `/d`，对 `/d2/x` 的操作不命中 `/d`。
15. **epoll/poll/select 就绪**：`epoll_create1` + `epoll_ctl(ADD)` 加 inotify fd，`eventfd` 或生产事件前 `epoll_wait(timeout=0)` 无就绪；产生一条事件后 `epoll_wait(0)` 报该 fd 就绪（`EPOLLIN`）；读空后 `epoll_wait(0)` 不再就绪；`poll`/`select` 同口径（用已有 poll/pselect 引用即可）。
16. **重置与对象回收**：`inotify_init1` 初始无事件（新 fd `read` `-EAGAIN`）；关闭最后一个引用（`close`/`dup` 后）再新建 inotify 得到干净队列（无上一实例残余事件）；`arkrtos_linux_abi_reset()` 后无残留。
17. **旧断言不回归**：T3 既有 inotify 用例（`add_watch` 无事件位默认 `ALL_EVENTS`、同路径复用 wd、坏 wd `-EINVAL`、非 inotify `-EINVAL`、坏 fd `-EBADF` 等）原样通过。**T91 订正**：原「`rm_watch` 后 `read` `-EAGAIN`」一条按内核语义改为 `rm_watch` 回 0 → `read(16)` 回 16 且 `wd` 命中、`mask=IN_IGNORED`、`cookie=0`、`len=0` → 再读 `-EAGAIN`（见 T91 判据文档 §2.6）。
18. **覆盖率**：`coverage_gate.py` 的 `arkrtos_linux_abi` 并集 **≥ 97.60（基线只许上提，禁止 `--update`）**（本轮先按用户指示不每层跑全量门禁，最终统一跑并回填读数）。
19. **子门禁（每批快速验证）**：`linux_abi_gate` 14 passed；`warn_gate` 零告警；四档宿主构建/用例全绿；全量 `ci_gate --jobs 1` 在长期目标收尾时统一跑并如实记录（`api-doc` 用户 WIP 留红）。

### 2.2 反假绿（坏样本必须被判红）

1. `lx_ino_read` 回一份全 0 的 16 字节「事件」冒充有事件：判据 2 解出的 `wd/mask` 与 `IN_OPEN` 不符，红。
2. 钩子不看 watch 的 mask：判据 2/13 里 `IN_ACCESS` watch 收到 `IN_OPEN`，或非目标路径收到事件（判据 14），红。
3. 事件不在成功点发：失败 `open`/`unlink`/`mkdir`/`rename`/`ftruncate` 产生事件，判据 4/6/7/8/9 红。
4. `add_watch` 不按判序（先 `-ENOENT` 前查 mask 或漏 `IN_MASK_CREATE|IN_MASK_ADD` 冲突、漏 `IN_ONLYDIR` `-ENOTDIR`、`IN_MASK_ADD` 覆盖而不是或、`IN_MASK_CREATE` 改旧 mask）：判据 3 红。
5. 存进 watch 的 mask 没剥控制位，导致 `IN_MASK_ADD`/`IN_ONLYDIR` 被当事件位匹配或影响 `ALL_EVENTS` 默认判定：判据 3 红。
6. `read` 首条装不下只返回部分头就消费/推进队列：判据 12 红。
7. 后续记录装不下时把半条写进用户缓冲或消费掉：判据 12 红。
8. 队列满不标 `IN_Q_OVERFLOW` 或每多一条都追加溢出记录、或读后不清溢出标记：判据 13 红。
9. `IN_ONESHOT` 只发事件不撤销 watch、不发 `IN_IGNORED`：判据 11 红。
10. `unlink`/`rmdir` 后 watch 未撤销（仍可被触发/`rm_watch` 仍成功）或顺序不是 `DELETE_SELF`→`IN_IGNORED`：判据 7 红。
11. `rename` 后 watch 还指老路径，或两条事件 cookie 不一致/为 0：判据 8 红。
12. `mkdirk` 事件不带 `IN_ISDIR` 或名字区没有按 4 字节对齐/NUL 结尾：判据 6 红。
13. `sel_rd_ready` 不随队列变化（写死 0 或恒 1）：判据 15 红。
14. 显式 `rm_watch` 后补了 `IN_IGNORED` 把旧断言（`-EAGAIN`）弄红：判据 17 红。（**T91 订正**：旧判据已按内核语义订正为期待 `IN_IGNORED`；反假绿改为「`rm_watch` 成功却不排 `IN_IGNORED`、或 `wd/mask/cookie/len` 不对、或失败路径也排事件」判红。）
15. 对象回收不清队列，新 inotify 读到上一实例的事件：判据 16 红。
