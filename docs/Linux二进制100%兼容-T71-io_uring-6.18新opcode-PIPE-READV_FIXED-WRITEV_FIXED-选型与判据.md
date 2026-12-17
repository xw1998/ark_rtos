# T71：io_uring 6.18 新 opcode：PIPE(62)/READV_FIXED(60)/WRITEV_FIXED(61)（选型与判据，起批前冻结）

日期：2026-12-17　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T70 后本层 io_uring 已有 50 个 opcode（SELECT+SOCKET）/ 39 位（仅 SELECT）/ 47 位（仅 SOCKET）/ 36 位（都无），
但 Linux 6.18 的 `READV_FIXED(60)`、`WRITEV_FIXED(61)`、`PIPE(62)` 仍落 `res=-EINVAL`（probe 位为 0）。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t71_probe.c`～`t71_probe4.c` 实测补齐
三个 opcode 的受限真实现：READV_FIXED/WRITEV_FIXED 复用注册缓冲表 `bv[]` 按 iovec 数组逐段校验并读/写真实文件内容
（本层 VFS 普通文件只读、memfd 可读写，pipe 上如实 `-EOPNOTSUPP`），PIPE 真实创建管道对象并按固定槽或普通 fd 两条路径安装、
把 0-based 槽号或 fd 号写回用户 `int[2]`（失败整条回滚），三者八档全编入，并如实写明边界。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`IORING_REGISTER_PROBE` 返回 op58..62 对应
`RECV_ZC/EPOLL_WAIT/READV_FIXED/WRITEV_FIXED/PIPE`，bit58..62 全=1；提交后 CQE 可能异步到达，探针循环 `io_uring_enter(..., GETEVENTS)` 取 CQE）：

| 用例 | WSL 6.18 实测 | 本层现状（T70） | 本批判定 |
|------|---------------|------------------|---------|
| 候选取舍 | 残余 opcode：`LINK_TIMEOUT(15)` 依赖 IO_LINK 链语义、`PROVIDE_BUFFERS(31)/REMOVE_BUFFERS(32)` 需 pbuf 环、`READ_MULTISHOT(49)` 需 socket multishot、`WAITID(50)/FUTEX_*`(51..53) 需 wait 对象；op58 `RECV_ZC` 需 zcrx 硬件零拷贝、op59 `EPOLL_WAIT` 需异步等待队列；`READV_FIXED(60)`/`WRITEV_FIXED(61)` 复用本层已有 `bv[]` 与 `lx_iov_get`，`PIPE(62)` 复用本层已有管道对象与固定槽表 `ff[]` | 本层已有 `LX_URING_FIXED_BUFS_MAX=4` 注册缓冲表 `bv[]`、`LX_PIPE_MAX=8` 管道对象、`ff[16]` 固定文件槽表、`lx_uring_rw`/`lx_uring_rwv`/`lx_uring_pick_file` | **选 READV_FIXED(60)/WRITEV_FIXED(61)/PIPE(62)，八档全编入；op58/59 与其余异步 opcode 本批不动** |
| opcode 号确认 | op60/op61/op62 已命名并进 PROBE 位；op58/59 本批不选 | op60/61/62 `res=-EINVAL`、probe 位 0 | **READV_FIXED=60、WRITEV_FIXED=61、PIPE=62；probe 都无 36→39（+3）、仅 SELECT 39→42（+3）、仅 SOCKET 47→50（+3）、SELECT+SOCKET 50→53（+3）** |
| RECV_ZC/EPOLL_WAIT 不选理由 | 实测 op58 需 zcrx 注册资源、op59 需异步 epoll 就绪队列 | 无 zcrx、无异步等待队列 | **本批不实现，保持 `-EINVAL`/probe 位 0** |
| PIPE 字段映射与 prep 闸门 | `opcode=62`，`addr@16`=用户 `int[2]*` 写回 fd/槽号；`rw_flags@28`=`pipe_flags`；`fd@4`/`off@8`/`addr3@48`/`ioprio@2` 任一非 0 → `-EINVAL(-22)`；`addr=0` → `-EFAULT(-14)`；`len@24` 忽略（`len=7` 仍 `res=0`） | 无 | **同：`ioprio`/`fd`/`off`/`addr3` 非 0 → `-EINVAL`；`addr` 写回失败（坏指针/`addr=0`）→ `-EFAULT`；`len` 忽略** |
| PIPE pipe_flags 合法集 | 合法：0、`O_CLOEXEC(0x80000)`、`O_NONBLOCK(0x800)`；`O_DIRECT(0x4000)` 实测接受（`res=0`）；`1`/`0x10000000`/`0x40000000`/`0x80000000` → `-EINVAL`；`O_EXCL(0x80)`/`O_NOTIFICATION_PIPE(0x80)` → `-65`（`-ENOPKG`，WSL 无 watch_queue） | 未定义 `LX_O_DIRECT`/`LX_ENOPKG` | **同：白名单 `O_CLOEXEC|O_NONBLOCK|O_DIRECT`（`O_DIRECT` 仅接受不生效）；`O_NOTIFICATION_PIPE`/`O_EXCL` 位 → 新增 `LX_ENOPKG(65)` 如实返回；其余位 `-EINVAL`** |
| PIPE 普通 fd 路径 | `file_index@44==0`：成功 `res=0`，用户 `fds[2]` 为两个真实可读写 pipe fd（`fcntl` 反映 FD_CLOEXEC/NONBLOCK）；返回例 `fds={4,6}`（按空闲 fd 号分配）；`len` 忽略 | 本层 `lx_pipe2` 已有完整创建/回滚范式 | **同：按 `lx_pipe2` 口径分配管道对象/OFD/两个 fd 槽位，设 CLOEXEC/NONBLOCK 与 `LX_FD_PIPE_R/W`，写回实际 fd 号（3+idx 口径）；写回失败释放两 fd 并撤管道回 `-EFAULT`** |
| PIPE 固定槽路径（1-based→0-based） | `file_index!=0` 走固定槽安装：`file_index` 为 **1-based**（读端占 0-based 槽 `file_index-1`，写端占下一槽 `file_index`）；成功写回用户 `fds[2]` 为 **0-based 槽号**（`file_index=2` → `fds={1,2}`，槽 0 原文件保留；`file_index=1` 允许**覆盖**已有槽 0，写回 `fds={0,1}`，不报 EBUSY）；`file_index=2 + O_NONBLOCK` 成功；`file_index=2 + O_CLOEXEC` → `-EINVAL(-22)` | 本层 `ACCEPT` 已有 1-based `file_index` 口径与固定槽安装范式（`LX_URING_FIXED_FILES_MAX=16`） | **同：`file_index` 1-based，读端槽 `file_index-1`、写端槽 `file_index`；写回 0-based 槽号 `int fds[2]`；允许覆盖已有槽（先 `lx_uring_ff_clear` 再装）；固定路径带 `O_CLOEXEC` → `-EINVAL`；`O_NONBLOCK` 允许** |
| PIPE INDEX_ALLOC | `file_index=IORING_FILE_INDEX_ALLOC(0xFFFFFFFF)` → `res=0`，写回 0-based 槽号（实测因 `alloc_hint` 取到 `{7,3}`，不保证最低空槽）；ALLOC + `O_CLOEXEC` → `-EINVAL`；表满 ALLOC → `-ENFILE(-23)` | 本层 `ACCEPT` 的 ALLOC 直接 `-ENFILE`（未做槽分配） | **同：ALLOC 在固定表 `ff[0..ff_n-1]` 中取最低的两个相邻/可用空槽安装（本层简化口径，WSL 顺序差异记边界）；无空槽/表满/未注册（`ff_n==0`）→ `-ENFILE`；ALLOC + `O_CLOEXEC` → `-EINVAL`** |
| PIPE 错误面与回滚 | 第二槽越界（表长 8，`file_index=8`；表长 4，`file_index=4`）→ `-EINVAL(-22)` 且**回滚已装的第一槽**（槽位变空，原文件不恢复）；坏用户指针 `addr=1` + 固定槽 → `-EFAULT(-14)` 且两槽均回滚；未注册固定表 + `file_index=1` → `-ENXIO(-6)`；未注册固定表 + ALLOC → `-ENFILE(-23)`；表满 + ALLOC + 坏指针 → `-ENFILE`（ENFILE 先于 EFAULT） | 本层有 `lx_uring_ff_clear`/`lx_uring_ref_inc` 清理范式 | **同：表未注册（`ff_n==0`）走固定路径 → `-ENXIO`，ALLOC → `-ENFILE`；首槽或次槽越界/表满 → `-EINVAL`（非 ALLOC）/`-ENFILE`（ALLOC）且回滚；写回失败 → 回滚两槽并 `-EFAULT`；判序：`ff_n`/ALLOC 容量判定先于 `copy_to_user`** |
| PIPE SQE flags | `0x1(FIXED_FILE)` 接受且正常出普通 pipe（`res=0`）；`0x4(IO_LINK)` 接受；`0x8`/`0x10` 接受；`0x20` → `-95`；`0x80` → `-EINVAL`；`0x40(CQE_SKIP_SUCCESS)` 成功无 CQE | 顶层白名单按 opcode 放行 `IO_LINK`，其它未知位 `-EINVAL` | **同：`FIXED_FILE` 对 PIPE 不改变路径（文件槽参数在 `file_index@44` 而非 `fd@4`），`IO_LINK` 接受并忽略链语义，其它未知位 `-EINVAL`（WSL 接受的 `0x8`/`0x10`/`0x40` 与 `0x20→-95` 记边界）** |
| READV_FIXED/WRITEV_FIXED 字段 | `opcode=60/61`：`off@8=ki_pos`（`~0ull` 走文件游标并推进）、`addr@16`=用户 `struct iovec*`、`len@24`=nr_iovs、`rw_flags@28`=rw_flags（忽略）、`buf_index@40` 选注册缓冲槽；`addr3` 忽略（`addr3=1` 仍成功）；`ioprio@2` 非 0 → `-EINVAL` | 本层无 | **同：`ioprio` 非 0 → `-EINVAL`；`addr3`/`rw_flags` 忽略；`len`=nr_iovs、`addr`=iovec 数组指针、`buf_index` 选 `bv[]`；`off=~0` 走游标并前进** |
| READV_FIXED/WRITEV_FIXED iovec 校验 | 注册缓冲 `reg={buf,4096}`：2 个 iov(3B+5B) 写 `res=8` 读回分别落入两段；`buf_index` 越界/未注册 → `-EFAULT(-14)`；某 iov 与 `buf_index` 对应缓冲不符（落在别的缓冲）→ `-EFAULT`；iov 越界（`base=buf+4090 len=100`）→ `-EFAULT`；`iov_len=0` → `-EFAULT`（普通 READV 跳过零长段，FIXED 版不跳过）；坏 uvec 指针 `addr=1` → `-EFAULT`；`nr_iovs=0` → `res=0`；`iov_len=~0` → `-EINVAL(-22)`；`nr_iovs=1025` → `-EINVAL` | 本层 `READ_FIXED` 已有 `bindex >= bufs_n`/区间校验 → `-EFAULT`、`LX_IOV_MAX=1024`、`lx_iov_get` | **同：`bindex >= bufs_n` → `-EFAULT`；`nr_iovs > LX_IOV_MAX(1024)` → `-EINVAL`；`nr_iovs==0` → `0`；读入每个 iovec（失败 `-EFAULT`）；每段 `iov_len==0` → `-EFAULT`、`(base,len)` 不完整落在 `bv[bindex]` 区间内 → `-EFAULT`、`iov_len > 0xFFFFFFFF` 或总长溢出 → `-EINVAL`；逐段按序真实读/写** |
| READV_FIXED/WRITEV_FIXED 判序 | 坏 fd + 坏 uvec → `-EFAULT`（uvec 拷贝 prep 先于 fd）；坏 fd 9999 → `-EBADF(-9)`；坏 fd + 坏 `buf_index` → `-EBADF`（fd 先于 buf_index）；坏 fd + 坏 `buf_index` + `ioprio=1` → `-EINVAL`（ioprio 最先）；好 fd + 坏 `buf_index` + iov 落在 buf0 → `-EFAULT` | 无 | **同：`ioprio` 非 0 → `-EINVAL` → 预读校验 iovec 参数（`nr_iovs>1024` → `-EINVAL`，读用户 iovec 失败 → `-EFAULT`）→ `lx_uring_pick_file`（`-EBADF`）→ `buf_index` 查表与各段区间/零长校验（`-EFAULT`/`-EINVAL`）→ 逐段读写** |
| READV_FIXED/WRITEV_FIXED 行为与文件种类 | 普通文件：writev_fixed 写 `"hello"` 5B → `res=5` 内容核对一致，readv_fixed 读回 5B → `res=5`；`off=~0` 用文件游标并按读入推进（pos=5）；`off=4G` 读 0 字节 `res=0`（不 EINVAL）；bad fd 9999 → `-EBADF`；`ioprio=0x6000`（IDLE class）→ `res=5`；FIXED_FILE 未注册 → `-EBADF`、注册后可正常用；pipe 上 writev_fixed/readv_fixed 可通 | 本层 `lx_uring_rw` 普通文件只读、memfd 读写、其它种类 `-EOPNOTSUPP`；`off > 0xFFFFFFFF` → `-EINVAL` | **同：复用 `lx_uring_rw` 口径 —— memfd 可读写、普通文件只读（写普通文件 `-EOPNOTSUPP`）、pipe/socket 等其它种类 `-EOPNOTSUPP`；`off=~0` 游标推进，`off>4G` 按本层 32 位偏移 `-EINVAL`（记边界）；`FIXED_FILE` 走 `lx_uring_pick_file`** |
| READV_FIXED/WRITEV_FIXED SQE flags | `0x2(DRAIN)`/`0x8`/`0x10` 成功；`0x20` → `-95`；`0x40(CQE_SKIP_SUCCESS)` 成功无 CQE；`0x80` → `-EINVAL` | 顶层白名单按 opcode 放行 `IO_LINK` | **同：`FIXED_FILE` 走 `lx_uring_pick_file`、`IO_LINK` 接受忽略、其它未知位 `-EINVAL`（WSL 的 `0x2`/`0x8`/`0x10`/`0x40`/`0x20` 差异记边界）** |
| 编译告警/档位 | — | — | **八档全编入（不依赖 SELECT/SOCKET）：都无 39 位、仅 SELECT 42 位、仅 SOCKET 50 位、SELECT+SOCKET 53 位** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `READV_FIXED(60)`/`WRITEV_FIXED(61)`/`PIPE(62)` 三个 opcode，八档全编入：probe 都无 36→39 位（+3）、
   仅 SELECT 39→42 位（+3）、仅 SOCKET 47→50 位（+3）、SELECT+SOCKET 50→53 位（+3）；`LINK_TIMEOUT(15)`/`PROVIDE_BUFFERS(31)`/
   `REMOVE_BUFFERS(32)`/`READ_MULTISHOT(49)`/`WAITID(50)`/`FUTEX_*`(51..53) 与 `RECV_ZC(58)`/`EPOLL_WAIT(59)` 仍为 0。
2. `READV_FIXED`/`WRITEV_FIXED` 的文件种类沿用本层 `lx_uring_rw` 口径：memfd 可读写；普通文件只读（`WRITEV_FIXED` 对普通文件
   返回 `-EOPNOTSUPP`，WSL 上普通文件可写，记为差异）；pipe/socket/其它种类 `-EOPNOTSUPP`（WSL 上 pipe 可通，记为差异，不伪造）。
   每段操作内部仍走既有 `lx_uring_rw`（`off > 0xFFFFFFFF` → `-EINVAL`；WSL `off=4G` 读到 0 字节 `res=0`，记为差异）。
3. `READV_FIXED`/`WRITEV_FIXED` 的 iovec 校验严格按 T71 探针实测：`iov_len==0` → `-EFAULT`（与普通 READV 跳过零长段不同）、
   每段 `(iov_base, iov_len)` 必须完整落在 `bv[buf_index]` 区间内否则 `-EFAULT`、`nr_iovs > LX_IOV_MAX(1024)` → `-EINVAL`、
   `nr_iovs==0` → `0`、`iov_len > 0xFFFFFFFF` 或总长溢出 → `-EINVAL`；`bindex >= bufs_n` → `-EFAULT`。
4. `READV_FIXED`/`WRITEV_FIXED` 判序：`ioprio` 非 0 → `-EINVAL`（本层与 T57 起的 ioprio 口径一致；WSL `ioprio=0x6000` 合法 class
   实测成功，记为差异）→ 预读 iovec 数组（`nr_iovs > LX_IOV_MAX` 先 `-EINVAL`、读用户内存失败 `-EFAULT`）→ `lx_uring_pick_file`
   （`-EBADF`）→ `buf_index` 越界与区间/零长校验 → 逐段读写。逐段读到短读/短写即停并返回累计字节。`FIXED_FILE` 走固定文件表。
5. `READV_FIXED`/`WRITEV_FIXED` SQE flags 沿用顶层白名单：`IOSQE_FIXED_FILE(0x1)` + `IOSQE_IO_LINK(0x4)`（接受并忽略链语义），
   其它未知位 → `-EINVAL`；WSL 接受的 `0x2`/`0x8`/`0x10`/`0x40` 与 `0x20→-95` 记为差异。
6. `PIPE` 普通路径（`file_index==0`）：真实创建管道对象（`s_pipe` 槽位、两 OFD、两个进程 fd 槽），写回实际 fd 号；`pipe_flags`
   白名单 `O_CLOEXEC|O_NONBLOCK|O_DIRECT`（`O_DIRECT` 仅接受不生效，对齐 WSL 实测 `res=0`）；`O_NOTIFICATION_PIPE(0x80)` → 新增
   `LX_ENOPKG(65)` 如实返回（WSL 无 watch_queue 回 `-65`）；其它位 → `-EINVAL`。写回用户 `int[2]` 失败时释放两 fd、撤销管道
   与 OFD 并返回 `-EFAULT`。
7. `PIPE` 固定槽路径（`file_index!=0`）按 WSL 6.18 实测口径：`file_index` 为 **1-based**，读端装 0-based 槽 `file_index-1`、写端装
   0-based 槽 `file_index`；成功把 **0-based 槽号** `int fds[2]` 写回用户 `addr`；允许覆盖已有槽（先清该槽，不报 EBUSY）；
   固定路径带 `O_CLOEXEC` → `-EINVAL`；`O_NONBLOCK` 允许并反映在写端 OFD。第二槽越界（槽号 `>= ff_n` 或 `>= LX_URING_FIXED_FILES_MAX`）
   或安装失败时回滚已装的第一槽（槽位清空，原文件不恢复，对齐 WSL 实测）并返回 `-EINVAL`；写回失败回滚两槽并 `-EFAULT`。
8. `PIPE` 固定槽 `IORING_FILE_INDEX_ALLOC(0xFFFFFFFF)`：本层在 `ff[0..ff_n-1]` 中取最低的可用空闲槽对安装（若不相邻则找最小
   两个空闲槽；WSL 受 `alloc_hint` 影响返回槽序不保证最低，记为差异）；空槽不足/表满 → `-ENFILE`；ALLOC + `O_CLOEXEC` → `-EINVAL`；
   未注册固定表（`ff_n==0`）时非 ALLOC 固定槽 → `-ENXIO`，ALLOC → `-ENFILE`（WSL 实测）；容量/未注册判定先于 `copy_to_user`
   （WSL 表满 + 坏指针 → `-ENFILE`）。
9. `PIPE` prep 闸门：`ioprio`/`fd`/`off`/`addr3` 任一非 0 → `-EINVAL`；`pipe_flags` 非白名单 → `-EINVAL`（`0x80` 位 → `LX_ENOPKG`）；
   `len` 忽略；SQE flags 同第 5 条白名单（`FIXED_FILE` 对 PIPE 不改变固定槽参数来源，`IO_LINK` 接受忽略）。
10. `PIPE` 成功时 `res=0`；`PIPE` 的失败不泄漏 fd/管道对象/OFD 槽位，不改变固定文件表（回滚后槽位为空）；固定路径安装的槽
    `cloexec=0`，新槽对 `FIXED_FD_INSTALL`/`FIXED_FILE` 可见并可正常读写。
11. 宿主用例覆盖 `READV_FIXED`/`WRITEV_FIXED` memfd 写入读回、多 iov、`off=~0` 游标推进、只读文件读、普通文件写 `-EOPNOTSUPP`、
   字段闸门、坏指针、越界、零长、未注册/越界 `buf_index`、`nr_iovs=0`/`>1024`、坏 fd、判序、`FIXED_FILE`；
   以及 `PIPE` 普通路径真实读写与 flags、固定槽 1-based→0-based 回写与读写、覆盖、ALLOC、未注册 `-ENXIO`、越界/坏指针回滚、
   `-ENOPKG`、prep 闸门与 SQE flags；不新增真板/QEMU 读数。
12. 旧 `T52`/`T54 E`/`T55 H`/`T56 H`/`T57 H`/`T58 J`/`T59 H`/`T61 G`/`T63 A`/`T64 A`/`T65 A`/`T66 A`/`T67 A`/`T68 A`/`T69 A`/`T70 A` 段 probe keep 集与计数
    在本批订正（八档各 +op60/op61/op62 位，计数 36/39/47/50→39/42/50/53）；不改系统调用号表、不触碰 17 个用户 WIP 文件。
13. 本批按用户指示**全部做完（实现+宿主用例+八档+三门禁）后一次性跑全量 `ci_gate.py --jobs 8`**（含 `coverage_gate` 与 `doc-index`；
    覆盖率基线 97.60 只升不降、不改阈值、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t71` 经 `io_uring_setup`/`io_uring_enter` 入口断言；本批三个 opcode 八档全编入，段内不依赖 SELECT/SOCKET）：
1. probe 与档位：八档 `REGISTER_PROBE` 计数为 都无 39 / 仅 SELECT 42 / 仅 SOCKET 50 / SELECT+SOCKET 53；八档 op60(READV_FIXED)=1、
   op61(WRITEV_FIXED)=1、op62(PIPE)=1；旧 T52/T54 E/…/T69 A/T70 A keep 集与计数同步订正为 39/42/50/53 并断言 op60/op61/op62。
2. READV_FIXED/WRITEV_FIXED 成功面：注册缓冲 `reg={buf,4096}`（memfd 内已有内容）→ `WRITEV_FIXED(buf_index=0, iov={buf+0,+5}, nr=1, off=0)`
   内容核对一致 `res==5`；`READV_FIXED` 同段读回 `res==5` 且字节一致；`off=~0` 用文件游标并推进（写后游标/读后游标匹配）；
   多 iov（2 段 3B+5B）写 `res==8` 读回 8B 且分别落入两段；`nr_iovs=0` → `res==0`；普通文件（只读文件）`READV_FIXED` 成功。
3. READV_FIXED/WRITEV_FIXED 错误面：`bindex>=bufs_n` → `-EFAULT`；iov 越界（`base=buf+4090,len=100`）→ `-EFAULT`；iov 落在别的注册缓冲 → `-EFAULT`；
   `iov_len=0` → `-EFAULT`；坏 uvec `addr=1` → `-EFAULT`；`iov_len=~0` → `-EINVAL`；`nr_iovs=1025` → `-EINVAL`；坏 fd 9999 → `-EBADF`；
   普通文件 `WRITEV_FIXED` → `-EOPNOTSUPP`；pipe 上 → `-EOPNOTSUPP`。
4. READV_FIXED/WRITEV_FIXED 判序面：坏 fd + 坏 uvec → `-EFAULT`；坏 fd + 坏 `buf_index` → `-EBADF`；坏 fd + 坏 `buf_index` + `ioprio=1` → `-EINVAL`；
   `ioprio=1`（好 fd）→ `-EINVAL`；`addr3=1` 忽略（成功）；未注册固定表 `FIXED_FILE` → `-EBADF`，注册 memfd 固定槽后 `READV_FIXED(fd=0,flags=FIXED_FILE)` 成功；
   `flags=0x80` → `-EINVAL`；`flags=IO_LINK` 接受并立即出 CQE。
5. PIPE 普通路径面：`PIPE(addr=&fds[2], pipe_flags=0)` → `res==0` 且 `fds[0]`/`fds[1]` 为真实可读写管道（写端写、读端读一致）；
   `O_CLOEXEC` → 两 fd 的 FD_CLOEXEC=1；`O_NONBLOCK` → 读端 O_NONBLOCK=1；`O_DIRECT(0x4000)` → `res==0`；
   `O_NOTIFICATION_PIPE(0x80)` → `-ENOPKG(-65)`；`pipe_flags=1`/`0x10000000`/`0x40000000`/`0x80000000` → `-EINVAL`。
6. PIPE 固定槽面：`REGISTER_FILES` 表长 8（槽 0、7 为 tfd）← `PIPE(file_index=2)` → `res==0`，写回 `fds=={1,2}`，槽 0 原文件仍在，
   `FIXED_FD_INSTALL(槽 1/2)` 后读写管道一致，槽 3..6 仍空（`-EBADF`）；`file_index=1` 覆盖槽 0 → `res==0`、`fds=={0,1}`、槽 0 变成管道；
   `file_index=2 + O_CLOEXEC` → `-EINVAL`；`file_index=2 + O_NONBLOCK` → `res==0 fds=={1,2}`；`file_index=8`（次槽越界）→ `-EINVAL`
   且槽 7 回滚为空、原槽 7 不恢复；表长 4 `file_index=4` → `-EINVAL` 且槽 3 回滚；`ALLOC` → `res==0` 且两槽写回 0-based 槽号并可读写；
   `ALLOC + O_CLOEXEC` → `-EINVAL`；表满 `ALLOC` → `-ENFILE`；未注册固定表 `file_index=1` → `-ENXIO(-6)`；未注册 `ALLOC` → `-ENFILE`；
   坏指针 `addr=1` + 固定槽 → `-EFAULT` 且两槽回滚为空；表满 + 坏指针 → `-ENFILE`。
7. PIPE prep 闸门与 flags 面：`fd=3`/`off=5`/`addr3=1`/`ioprio=1` → `-EINVAL`；`addr=0` → `-EFAULT`；`len=7` 忽略（`res==0`）；
   `flags=Ox1(FIXED_FILE)` → 普通管道成功；`flags=IO_LINK` → 成功；`flags=0x80` → `-EINVAL`。
8. 不回归面：T52～T70 既有 io_uring opcode 用例（READV/READ_FIXED/FILES_UPDATE/FIXED_FD_INSTALL/MSG_RING/URING_CMD 等）0 failed；
   三个新 opcode 失败不泄漏 fd/管道对象，不改变其它固定槽。
9. 档位隔离面：八档 op60/op61/op62 均为 1 且计数为 39/42/50/53（本批三个 opcode 不依赖 SELECT/SOCKET 编译开关）。
10. 反假绿——不得假成功：READV_FIXED/WRITEV_FIXED 必须真实把数据经 `lx_uring_rw` 写入/读出 memfd 并核对字节与返回长度，
    不得只回 `res=len` 不搬数据；PIPE 必须真实创建管道对象/OFD/fd 槽（写端写、读端读可验证）并真实占用/释放固定槽，
    不得只写回假槽号；固定槽安装必须把 OFD 快照装入 `ff[]` 且 `FIXED_FD_INSTALL` 可取出可读写。
11. 反假绿——回滚与判序不得缺：PIPE 次槽越界/写回失败必须回滚已装槽（断言槽为空）；`-ENXIO`/`-ENFILE`/`-EINVAL`/`-EFAULT`/`-ENOPKG`
    与 WSL 实测一致；READV_FIXED/WRITEV_FIXED 判序与错误码与 §1.2 一致；不得把不支持种类写成成功。
12. 反假绿——不得引入告警：八档 0 failed；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。
13. 反假绿——覆盖率：本批收尾一次性跑全量 `ci_gate.py --jobs 8` 须 0 failed、`coverage_gate` ≥97.60（禁 `--update`、不改阈值）、
    `doc-index` 通过（`api-doc` 因用户 WIP 注释预期 stale 失败，如实说明）。
14. 反假绿——范围纪律：不改系统调用号表、不碰 17 个用户 WIP 文件、不改无关代码；README 两处索引与路线图/已知限制回填一致。
15. 反假绿——编译一致性：`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 保持纯 CRLF，
    `docs/README.md`/`docs/README.en.md`/`docs/已知限制.md` 保持纯 LF，本判据文档纯 CRLF。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_READV_FIXED(60u)`/`LX_URING_OP_WRITEV_FIXED(61u)`/`LX_URING_OP_PIPE(62u)` 常量，
  `LX_O_DIRECT(0x4000)`、`LX_ENOPKG(65)` 常量；`lx_uring_op_supported` 无条件加 op60/op61/op62（注释改为 都无 39 / 仅 SELECT 42 /
  仅 SOCKET 50 / SELECT+SOCKET 53 位）；顶层 SQE flags 白名单放行三者的 `IOSQE_IO_LINK`；`lx_uring_exec` 加
  `case LX_URING_OP_READV_FIXED`/`WRITEV_FIXED`（ioprio → 预读 iovec → pick_file → buf_index/区间/零长校验 → 逐段 `lx_uring_rw`）
  与 `case LX_URING_OP_PIPE`（prep 闸门、pipe_flags、建管道、普通 fd 或固定槽安装/覆盖/ALLOC/回滚、写回用户 `int[2]`）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t71` 与 main 接线；旧各批 probe 计数与 keep 集订正为 39/42/50/53 并断言 op60/op61/op62。
- 路线图 §3/§3.1/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
