# T59：io_uring 同步 opcode 扩展：FILES_UPDATE / FIXED_FD_INSTALL / FTRUNCATE（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

本层 io_uring 已有 28 个同步 opcode 真实现（T52–T58），但 `FILES_UPDATE(20)`、
`FIXED_FD_INSTALL(54)`、`FTRUNCATE(55)` 三个 opcode 仍落 `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t59_probe3.c`～`t59_probe6.c`
实测与 Linux 6.18 `io_uring/rsrc.c` `filetable.c` `openclose.c` `truncate.c` 源码判序，
补齐三个 opcode：FILES_UPDATE 的偏移更新/清槽/索引分配（INDEX_ALLOC，含槽号写回），
FIXED_FD_INSTALL 把固定槽装成普通新 fd（默认 O_CLOEXEC，NO_CLOEXEC 可关，固定槽保留），
FTRUNCATE 以 `off@8` 为新长度截断 memfd/secmem/普通文件（固定槽与普通 fd 均可）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`off` 是 u64 不是用户指针）：

| 用例 | WSL 6.18 实测 | 本层现状（T58） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`FILES_UPDATE=20`、`FIXED_FD_INSTALL=54`、`FTRUNCATE=55` | 头文件枚举/内核 opdef 一致 | `-EINVAL` | **做成真实现** |
| `FILES_UPDATE` 字段：`off@8`=offset（低 32 位）、`addr@16`=用户 fd 数组、`len@24`=条数；`rw_flags@28`/`splice_fd_in@44` 必须 0 | `rw_flags=1`/`splice_fd_in=1` → `-EINVAL`；`fd@4` 忽略；`addr3@48` 忽略（`addr3=1` 仍成功回 1） | `-EINVAL` | **同字段与判序；addr3 忽略** |
| `FILES_UPDATE` `IOSQE_FIXED_FILE` / `IOSQE_BUFFER_SELECT` | FIXED → `-EINVAL`(22)；BUFFER_SELECT → `-EOPNOTSUPP`(95) | 全局 SQE flag 校验非 FIXED 位全 `-EINVAL` | **FIXED → `-EINVAL`；其余 flag 沿用本层全局 `-EINVAL`（边界 6）** |
| `FILES_UPDATE` `ioprio!=0` / `len=0` | `-EINVAL`(22)（均先于表/地址检查） | — | **同判序** |
| `FILES_UPDATE` 未注册固定表 | `-ENXIO`(6)（先于越界/地址/INDEX_ALLOC） | — | **同 errno** |
| `FILES_UPDATE` 偏移路径：`offset+nr` u32 溢出 | `off=0xFFFFFFFE len=2` → `-EOVERFLOW`(75) | — | **同 errno** |
| `FILES_UPDATE` 偏移路径越界 | `off=5 len=1` → `-EINVAL`；`off=1 len=2`(表长 2) → `-EINVAL`；越界配 `addr=0` 仍 `-EINVAL`（范围先于 EFAULT） | — | **同 errno 与判序** |
| `FILES_UPDATE` 偏移路径 `addr=0`（范围内） | `-EFAULT`(14) | — | **同** |
| `FILES_UPDATE` 偏移路径成功/清槽 | 返回更新条数（1/2）；`-1` 清槽；成功后固定读得到新内容 | — | **同；部分失败沿用 T52 语义（返回已更新数、坏槽及后续槽清空）** |
| `FILES_UPDATE` `off=4G`（高位非 0、低 32=0） | 低 32 位截断后按槽 0 更新 → 1 | — | **同：offset = `(uint32)off`** |
| `FILES_UPDATE` `INDEX_ALLOC`（低 32 = `0xFFFFFFFF`，含 `off=-1u64`） | 满表 → `-ENFILE`(23)；清槽 1 后 `len=1` → 回 1 且用户数组写回槽号 1、固定读槽 1 得新内容；清槽 0 后写回 0；`[good,bad]` 2 空槽 → 回 1；`[good,good]` 仅 1 空槽 → 回 1；`addr=0` → `-EFAULT`；`len=0` → `-EINVAL` | `-EINVAL` | **做成真实现：取最低空闲槽、安装并写回槽号；失败 break 返回已装数** |
| `FIXED_FD_INSTALL` 字段：`fd@4`=固定槽号（带 `IOSQE_FIXED_FILE`）；`off@8`/`addr@16`/`len@24`/`buf_index`/`splice_fd_in@44`/`addr3@48` 必须全 0 | 任一非 0 → `-EINVAL`(22)（含 `off=1`/`addr=1`/`len=1`/`buf_index=1`/`splice_fd_in=1`/`addr3=1`） | `-EINVAL` | **同** |
| `FIXED_FD_INSTALL` 无 `IOSQE_FIXED_FILE` | `-EBADF`(9)；无 FIXED + `off=1` → `-EINVAL`（字段先于 FIXED）；无 FIXED + `flags=2` → `-EBADF`（FIXED 先于 flags 掩码） | — | **同判序** |
| `FIXED_FD_INSTALL` `install_fd_flags@28` | 仅 bit0 `NO_CLOEXEC(1)`；`flags=2`/`0x100` → `-EINVAL`；默认新 fd `FD_CLOEXEC=1`，带 1 时 `FD_CLOEXEC=0` | — | **同** |
| `FIXED_FD_INSTALL` 成功语义 | 回新 fd 号（9、10…）；新 fd 可读同内容、共享 OFD；固定槽保留可重复安装；越界/空槽/`fd=-1`/无表 → `-EBADF`；`ioprio=1` → `-EINVAL` | `-EINVAL` | **同：`lx_fd_install_snap(快照, cloexec)`** |
| `FTRUNCATE` 字段：`fd@4`=目标 fd/固定槽；`off@8`=新长度（u64）；`rw_flags@28`/`addr@16`/`len@24`/`buf_index`/`splice_fd_in@44`/`addr3@48` 必须全 0 | `off=5 len=5`/`addr=1`/`rw_flags=1`/`buf_index=1`/`splice_fd_in=1`/`addr3=1` → `-EINVAL`；坏 fd + `rw_flags=1`/`len=1` → `-EINVAL`（prep 先于 fd） | `-EINVAL` | **同判序** |
| `FTRUNCATE` `off` 符号 | `off=-1` / `off=LLONG_MIN` → `-EINVAL`；坏 fd + `off=-1` → `-EBADF`（fd 先于 off 符号）；`off=LLONG_MAX`/`off=4G` 稀疏成功回 0 | — | **负值 `-EINVAL`；>32 位本层 `-EINVAL`（边界 2）；fd 先于 off** |
| `FTRUNCATE` 对象类型 | memfd `off=5` → 0 且 size=5 内容截断；`off=20` 增长；`off=0` → 0；管道读/写端 → `-EINVAL`；目录 → `-EINVAL`；O_RDONLY 文件 → `-EINVAL`；常规文件 off=3 → 0 且真截断 | syscall `ftruncate` 对目录 `-EISDIR` | **io_uring 层目录按 WSL `-EINVAL`；syscall 版保持 `-EISDIR`（边界 3）** |
| `FTRUNCATE` 固定文件槽 | 注册 memfd 槽 0 后 `IOSQE_FIXED_FILE` + `fd=0` + `off=4` → 0 且对象长度 4；未注册槽 → `-EBADF`；带 `fd=0` 但无 FIXED（stdin）→ `-EINVAL` | — | **同** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `FILES_UPDATE(20)`、`FIXED_FD_INSTALL(54)`、`FTRUNCATE(55)` 三个同步 opcode；
   其余 SQE opcode（`POLL_ADD`/`TIMEOUT`/`SENDMSG` 等）仍 `res=-EINVAL`，
   `lx_uring_op_supported` 只多标这三位（由 28 位变 31 位）。
2. `FTRUNCATE` 长度口径：`off` 按有符号判断（`(int64)off < 0` → `-EINVAL`）；
   本层文件/对象长度只有 32 位，`> 0xFFFFFFFF` 一律 `-EINVAL`（WSL 对 `4G`/`LLONG_MAX` 稀疏文件回 0，属本层差异如实登记）；
   memfd 容量沿用 `LX_MEMFD_BYTES`(4096) 上限（超限 `-EINVAL`），seals 先于容量检查沿用 T35/既有 `lx_ftruncate` 口径。
3. 目录：syscall 版 `ftruncate` 保持既有 `-EISDIR`；io_uring `FTRUNCATE(55)` 按 WSL 实测回 `-EINVAL`。
4. 常规文件截断走本层 `arkrtos_vfs_app_truncate_path`（VFS 卷，非真实磁盘），只读 fd 先回 `-EINVAL` 且不打破租约（沿用 T41）；
   写入类 VFS 能力边界与 syscall `ftruncate` 完全一致，两入口共用 `lx_ftruncate_core`。
5. `FILES_UPDATE` 偏移路径的部分失败语义沿用 T52 `REG_FILES_UPDATE`（首条坏 fd → `-EBADF` 并清槽；
   中间坏 fd → 返回已更新数，坏槽及后续槽清空）；`-1` 清槽、其他负 fd 按坏 fd（T52 口径，未单独区分内核 `IORING_REGISTER_FILES_SKIP`）。
6. SQE flags：本层全局只认 `IOSQE_FIXED_FILE(0x1)`，其余位一律 `-EINVAL`；
   WSL 实测 `FILES_UPDATE` 带 `IOSQE_BUFFER_SELECT` 回 `-EOPNOTSUPP(95)`，属本层既有全局校验差异，本批不动（避免改红 T52 既有断言）。
7. `FILES_UPDATE` 索引分配（`INDEX_ALLOC`）写回的是**分配到的固定槽号（0 起）**到用户数组对应项，与 WSL 实测一致；
   内核 bitmap 的 `alloc_hint` 挑哪个空槽可随历史而变，本层固定取最低空闲槽（可观察结果一致：写回槽号 + 槽内是该 fd）。
   `off` 一律先取低 32 位再判是否为 `0xFFFFFFFF`（WSL `off=4G` 等价槽 0、`off=-1u64` 等价 INDEX_ALLOC）。
8. `FILES_UPDATE` 判序按内核 `__io_register_rsrc_update`：u32 溢出 `-EOVERFLOW` → 表未注册 `-ENXIO` → 越界 `-EINVAL` → `addr==0` `-EFAULT`；
   INDEX_ALLOC 路径：表未注册 `-ENXIO` → `addr==0` `-EFAULT` → 逐条（读 fd、坏 fd `-EBADF`、无空槽 `-ENFILE`、写回槽号失败 `-EFAULT` 并回滚）。
9. `FIXED_FD_INSTALL` 新 fd 经 `lx_fd_install_snap`（沿用 T31 SCM_RIGHTS 的 `lx_fd_clone_fromp` 引用计数，固定槽与普通槽共享 OFD）；
   fd 表满沿用该函数既有 `-ENFILE`（Linux `receive_fd` 为 `-EMFILE`，T31 既有口径，差异如实登记）；
   内核 `REQ_F_CREDS → -EPERM` 分支本层不触发（无 creds 传递）。
10. 不新增系统调用号、不改号表；不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量 `ci_gate`/`coverage_gate`（留长期目标收尾统一跑）。
11. 旧 `T54 E`/`T55 H`/`T57 H`/`T58 J` 段 probe keep 集在本批订正为 31 位（加 20/54/55），
    旧 `T58 J` 中 op20 仍为 0 的断言订正为 1，并新增 op54/op55=1 断言。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t59` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. `FTRUNCATE` 成功面：memfd 写 10 字节后 `off=5` 回 0、长度 5、读回前 5 字节不变且第 5 字节起 EOF；`off=20` 回 0、长度 20、5..19 为 0；`off=0` 回 0、长度 0；固定槽（注册 memfd 槽 0）`IOSQE_FIXED_FILE off=4` 回 0 且同一 memfd 对象长度 4（普通 fd 读到 4）；常规文件（宿主 VFS）`off=3` 回 0、`s_fd.size` 更新、`g_stat_trunc` 记录 len=3；`user_data` 回显。
2. `FTRUNCATE` 参数闸门/判序面：`ioprio=1` → `-EINVAL`；`len=5`/`addr=1`/`rw_flags=1`/`buf_index=1`/`splice_fd_in=1`/`addr3=1` → `-EINVAL`；坏 fd + `rw_flags=1` → `-EINVAL`（prep 先于 fd）；坏 fd → `-EBADF`；坏 fd + `off=-1` → `-EBADF`（fd 先于 off 符号）；`off=-1`/`off=LLONG_MIN` → `-EINVAL`；`off=4G` → `-EINVAL`（边界 2）；未注册固定槽 → `-EBADF`；管道读/写端 → `-EINVAL`；目录 → `-EINVAL`（io_uring 层）；O_RDONLY 文件 → `-EINVAL`。
3. `FILES_UPDATE` 偏移路径成功面：注册 2 槽后 `off=0 len=1`（数组 `[新fd]`）回 1、槽 0 固定读为新内容；`off=1 len=2`（数组 `[fd, -1]`）回 2、槽 1 更新、槽 2 清空（固定读 `-EBADF`）；`user_data` 回显。
4. `FILES_UPDATE` 错误/判序面：`ioprio=1`/`IOSQE_FIXED_FILE`/`rw_flags=1`/`splice_fd_in=1` → `-EINVAL`；`len=0`（含 `addr=0`）→ `-EINVAL`；未注册表 → `-ENXIO`（含 `addr=0`）；`off=0xFFFFFFFE len=2` → `-EOVERFLOW`；`off=5 len=1`/`off=1 len=2` → `-EINVAL`（配 `addr=0` 仍 `-EINVAL`）；合法范围 `addr=0` → `-EFAULT`；首条坏 fd → `-EBADF` 且槽清空；中间坏 fd → 返回已更新数且坏槽及其后槽空；`addr3=1` 忽略（成功）。
5. `FILES_UPDATE` 索引分配面：`off` 低 32 位 = `0xFFFFFFFF` 时满表 → `-ENFILE`；清槽 1 后 `len=1` 回 1 且用户数组写回槽号 1、固定读槽 1 得新 fd 内容；清槽 0 后写回 0；`off=0x100000000`（低 32=0）走偏移路径回 1；`off=0xFFFFFFFFFFFFFFFF` 走 INDEX_ALLOC（满表 `-ENFILE`）；未注册表 → `-ENXIO`；`addr=0` → `-EFAULT`；`len=0` → `-EINVAL`；`[good,bad]` 2 空槽 → 1（首条落槽、数组写回槽号）；仅 1 空槽 `len=2` → 1。
6. `FIXED_FD_INSTALL` 成功面：注册 memfd 槽 0 后带 FIXED 无 flags 回新 fd（>=3）、`F_GETFD` 含 `FD_CLOEXEC`、读内容同源、共享 OFD 偏移；再次安装回另一个新 fd（固定槽仍保留）；`install_fd_flags=1` 时 `F_GETFD` 为 0；关掉新 fd 后固定槽仍可安装。
7. `FIXED_FD_INSTALL` 错误/判序面：`off`/`addr`/`len`/`buf_index`/`splice_fd_in`/`addr3` 任一非 0 → `-EINVAL`；无 FIXED 标志 → `-EBADF`；无 FIXED + `off=1` → `-EINVAL`（字段先于 FIXED）；无 FIXED + `flags=2` → `-EBADF`；带 FIXED + `flags=2`/`0x100` → `-EINVAL`；`ioprio=1` → `-EINVAL`；未注册槽/越界槽/`fd=-1`/无表 → `-EBADF`。
8. `lx_uring_op_supported`：`REGISTER_PROBE` 对 op 20/54/55 标 1；既有 28 位（0/1/2/3/4/5/8/17/18/19/21/22/23/24/25/28/30/33/34/35/36/37/38/39/41/42/43/44）仍为 1；`T54 E`/`T55 H`/`T57 H`/`T58 J` 段循环订正为 31 位 keep 集合并断言 op20/op54/op55 = 1；仍不支持位（6/11/40 等）为 0。
9. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
   `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
10. 不得让 `FTRUNCATE` 只返回 0 不真截断：memfd 截断到 5 后第 5 字节起必须 EOF；增长到 20 后 5..19 必须为 0；固定槽截断必须改变同一 memfd 对象（普通 fd 观测到新长度）。
11. 不得把 `FTRUNCATE` 的长度读成 `len@24` 或 `addr@16`：`off=5` 配 `len=0/addr=0` 必须成功且长度=5；`len=5` 配 `off=0` 必须 `-EINVAL`（证明 prep 校验了 len）。
12. 不得丢掉 `FTRUNCATE` 的符号检查或用无符号：`off=0xFFFFFFFFFFFFFFFF` 与 `off=0x8000000000000000` 必须 `-EINVAL`，而 `off=0/5` 必须成功；`off=4G` 必须 `-EINVAL`（边界 2）。
13. `FTRUNCATE` 对目录在 io_uring 层必须 `-EINVAL`（不是 `-EISDIR`），且 syscall 版 `ftruncate` 既有断言（目录 `-EISDIR`）不得被本次重构改红。
14. 不得把 `FILES_UPDATE` 的 `off` 当 64 位游标：`off=0x100000000`（低 32=0）必须走偏移路径更新槽 0；低 32 全 1（含 `0xFFFFFFFFFFFFFFFF`）必须走索引分配路径（满表 `-ENFILE`），不得回 `-EINVAL`。
15. `FILES_UPDATE` 索引分配必须把分配到的槽号写回用户数组且槽内必须是新 fd：数组初值须被覆盖成槽号，固定读该槽得到对应内容；不得只返回计数不写回。
16. `FILES_UPDATE` 不得在校验范围/表之前先读用户数组：`off=5 len=1` 配 `addr=0` 必须 `-EINVAL`；无表配 `addr=0` 必须 `-ENXIO`；`len=0` 配 `addr=0` 必须 `-EINVAL`（都不是 `-EFAULT`）。
17. 不得把坏 fd 当成功：首条坏 fd → `-EBADF` 且槽被清空；中间坏 fd 返回已更新数且坏槽及其后槽空。
18. `FIXED_FD_INSTALL` 必须真装出新 fd 且默认带 CLOEXEC、NO_CLOEXEC 时不带：`F_GETFD` 分别检出 `FD_CLOEXEC` 位；不得搬走/清掉固定槽（安装后固定槽仍可再次安装并再回新 fd）。
19. `FIXED_FD_INSTALL` 判序不得颠倒：无 FIXED + `off=1` 必须 `-EINVAL`（字段先）；无 FIXED + `flags=2` 必须 `-EBADF`（FIXED 先于 flags 掩码）；带 FIXED + `flags=2` 必须 `-EINVAL`。
20. 不得把未实现的 opcode 标进 `lx_uring_op_supported`；不得改号表/碰 17 个 WIP 文件；T52 `REGISTER_FILES_UPDATE` 与 T8 `ftruncate` 既有宿主断言不得被本次重构改红。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：T59 实现（`lx_ftruncate_core` 抽出 + `lx_uring_exec` 三个 case + `lx_uring_op_supported` 31 位 + `lx_fd_install_snap` 移至无条件区）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t59` 用例、main 接线、`T54 E`/`T55 H`/`T57 H`/`T58 J` probe keep 集订正为 31 位。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
