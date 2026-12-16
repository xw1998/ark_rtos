# T58：io_uring 同步 opcode 扩展：SPLICE / TEE（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

本层已有 syscall 版 `splice`(76)/`tee`(77)（T8 管道中转泵 + T33/T23 socketpair 入端），
但 io_uring 的 `SPLICE(30)` 与 `TEE(33)` 两个 opcode 仍落 SQE `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t58_probe.c`～`t58_probe5.c` 实测与
Linux 6.18 `io_uring/splice.c` 源码，把两个 opcode 按 Linux SQE 字段布局与判序补真实现，
并把 `lx_splice`/`lx_splice_sp_to_pipe`/`lx_tee` 拆出接受 `lx_fd_t*` 快照的非阻塞核心供两入口复用。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426)`；`off`/`off_in` 是**数值**不是用户指针，`-1` 表示 NULL）：

| 用例 | WSL 6.18 实测 | 本层现状（T57） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`SPLICE=30`、`TEE=33` | 头文件枚举与内核一致 | `-EINVAL` | **做成真实现** |
| `SPLICE` 字段：`fd@4`=out、`splice_fd_in@44`=in、`off@8`=off_out、`addr@16`(=`splice_off_in`)=off_in、`len@24`、`splice_flags@28` | file→pipe `off_in=5 len=4` 搬 4 读 "FGHI"；`off_in=-1` 用 OFD 偏移读 "ABCD"；memfd→pipe `off_in=2 len=4` 搬 "2345"；pipe→memfd `off_out=3 len=2` 写入偏移 3 | `-EINVAL` | **做成真实现** |
| `SPLICE` `off_in=-2`（非 -1 的负值） | `-EINVAL`(22) | — | **同 errno** |
| `SPLICE` 管道端带非 NULL 偏移（含 0 / -2） | `-ESPIPE`(29)（off_in 与 off_out 两侧均实测） | syscall 版为 `-EINVAL`（T8 口径，不改） | **io_uring 层 `-ESPIPE`** |
| `SPLICE` `splice_flags` 合法集 `0xF｜0x80000000`(FD_IN_FIXED) | `0x9` 成功搬 2；`0x10` → `-EINVAL`(22)；坏 out + `0x10` → `-EINVAL`（prep 先于 fd） | — | **同 errno 与判序** |
| `SPLICE` `ioprio != 0` | `-EINVAL`(22)；坏 out + `ioprio=1` 仍 `-EINVAL`（通用校验先于 prep/fd） | — | **同判序** |
| `SPLICE` `buf_index` / `rw_flags` 非 0 | 被忽略（`buf_index=1`、`rw_flags=1` 均正常搬 2） | — | **忽略，不校验** |
| `SPLICE` 坏 out / 坏 in / 两 fd 都坏 | `-EBADF`(9)；坏 out + `len=0` / 坏 in + `len=0` 仍 `-EBADF`（fd 先于 len） | — | **同判序：fd 先于 len** |
| `SPLICE` `len=0`（合法 fd） | 回 0（pipe→pipe、file→pipe 实测 0） | — | **同：fd 解析后即 0** |
| `SPLICE` 源空 + NONBLOCK / 目标满 + NONBLOCK | `-EAGAIN`(11) | — | **同 errno** |
| `SPLICE` 源 EOF（写端全关） | 搬 0 字节 | — | **同** |
| `SPLICE` 目标管道无读者 | `-EPIPE`(32) | — | **同 errno（沿用 lx_sig_raise(13)）** |
| `SPLICE` 非管道两端（file→memfd、file→file） | `-EINVAL`(22) | — | **同 errno** |
| `SPLICE` pipe→file | 搬 2 字节（Linux 真写文件） | syscall 版 `-EROFS`（T8，卷只读） | **沿用本层 `-EROFS`（边界 4）** |
| `SPLICE` socketpair→pipe | 带 NONBLOCK 时即便有数据也 `-EAGAIN`(11)；带 `off_in=0` 非 NULL → `-EINVAL`(22) | syscall 版 T33/T23 真搬字节 | **沿用本层 T33/T23 真搬（边界 5）；非 NULL 偏移 `-EINVAL`** |
| `SPLICE` 固定文件槽 | `out` 用 `IOSQE_FIXED_FILE` + `fd=槽号`，`in` 用 `splice_flags=0x80000000` + `splice_fd_in=槽号`：均成功搬 2；未注册/越界槽（in 或 out 任一侧）→ `-EBADF`(9)；`FD_IN_FIXED` 配普通 fd 当槽号越界 → `-EBADF` | — | **同判序与 errno** |
| `TEE` 字段：`fd@4`=out、`splice_fd_in@44`=in、`len@24`、`splice_flags@28`、`off@8` 与 `addr@16` **必须为 0**（非 -1） | 合法 `off=0 addr=0` 成功 tee 2 字节；`off=-1` / `addr=-1` / `off=1` / `addr=1` 均 `-EINVAL`(22)；坏 out + `off=1` 仍 `-EINVAL`（prep 先于 fd） | `-EINVAL` | **做成真实现：off/addr 必须 0** |
| `TEE` `splice_flags` 合法集 `0xF｜0x80000000` | `0x1`/`0x8`/`0xF` 均成功（低位忽略）；`0x10` → `-EINVAL`(22)；`ioprio=1` → `-EINVAL`；`buf_index=1` 忽略（成功） | — | **同** |
| `TEE` 成功/同一管道/非管道 | 成功回 len 且源不消费；同一管道 `-EINVAL`(22)；file 当 in 或 out 均 `-EINVAL`(22) | — | **同 errno** |
| `TEE` 坏 out / 坏 in / 坏 in + `len=0` | `-EBADF`(9)（fd 先于 len） | — | **同判序** |
| `TEE` `len=0` 空源 / `len=0` 合法 | 回 0 | — | **同** |
| `TEE` 源空 + NONBLOCK / 目标满 | `-EAGAIN`(11) | — | **同 errno** |
| `TEE` 源 EOF（写端全关） | 回 0 | — | **同** |
| `TEE` 目标管道无读者 | `-EPIPE`(32) | — | **同 errno（沿用 lx_sig_raise(13)）** |
| `TEE` 固定文件槽 | in 用 `FD_IN_FIXED`+槽号、out 用 `IOSQE_FIXED_FILE`+槽号：成功搬 2；未注册槽 `-EBADF` | — | **同** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `SPLICE(30)` 与 `TEE(33)` 两个同步 opcode；其余 SQE opcode
   （`POLL_ADD`/`TIMEOUT`/`SENDMSG` 等）仍 `res=-EINVAL`，
   `lx_uring_op_supported` 只多标这两位（由 26 位变 28 位）。
2. 数据搬运仍是 `LX_IO_CHUNK` 缓冲中转泵（T8 口径，不是零拷贝）：单地址空间没有可借 DMA 通道，
   不声称零拷贝；`SPLICE_F_MOVE/MORE/GIFT` 只是合法位、不改变实现。
3. io_uring 在本层同步内联执行（`io_uring_enter` 里逐条 SQE 调 `lx_uring_exec`），没有原生异步工作队列：
   实际会阻塞的场合（源空且写端还在 / 目标满且源有数据）**无论是否带 `SPLICE_F_NONBLOCK` 一律回 `-EAGAIN`**，不挂起、不睡；
   源 EOF 仍回 0（先判 EOF，再判 `-EAGAIN`）。Linux 侧不带 NONBLOCK 会在 worker 里挂起等待，这是本层差异。
4. 出端是真普通文件（`LX_FD_FILE`）时沿用本层 T8 `-EROFS` 口径（卷只读；write 走映射写回，splice 没有那条路）；
   WSL 6.18 实测 `SPLICE` pipe→file 会真写 2 字节，本层如实回 `-EROFS` 而非假绿。
5. `SPLICE` 入端是 socketpair(SOCK_STREAM) 时沿用本层 T33/T23 的 `lx_splice_sp_to_pipe` 语义（真搬字节到管道写端，非零拷贝）；
   WSL 6.18 探针带 NONBLOCK 时即便有数据也回 `-EAGAIN`，该差异如实登记；socketpair 入端带非 NULL 偏移（`off_in != -1`）回 `-EINVAL`（对齐 WSL 探针 `off_in=0` → `-EINVAL`）。
   出端是 socketpair 不在本层支持面内（`-EINVAL`）。
6. 偏移口径：`off@8`/`addr@16` 是数值（`-1`=NULL）；文件/memfd 偏移经本层既有 32 位偏移口径使用（同 syscall `splice` 的 `uint32` 截断）；
   除 `-1` 外的负值回 `-EINVAL`；管道两端带非 NULL 值（含 0）回 `-ESPIPE`（与 syscall T8 的 `-EINVAL` 不同，io_uring 层按 WSL 实测）。
7. `TEE` 的 `splice_flags` 低位 `0x1/0x4/0x8/0xF` 按 WSL 实测接受并忽略（不检查）；syscall 版 `tee` 保持 T8「仅 `SPLICE_F_NONBLOCK`」口径不变。
8. `-EPIPE` 时沿用本层 `lx_sig_raise(13u)` 置 SIGPIPE 待投递位（与 syscall 版 splice/tee/vmsplice 同口径）。
9. 判序按 WSL 6.18 + `io_uring/splice.c` 实测：
   - `SPLICE`：`ioprio != 0` → `-EINVAL` → prep（`splice_flags & ~(0xF｜0x80000000)` → `-EINVAL`）→ out fd 解析 → in fd 解析（各自 `-EBADF`，`IOSQE_FIXED_FILE`/`FD_IN_FIXED` 走 T52 固定表快照）→ `len==0` → 0 → 种类/偏移（`-EINVAL`/`-ESPIPE`/`-EROFS`）→ 搬运（0/正数/`-EPIPE`/`-EAGAIN`）。
   - `TEE`：`ioprio != 0` → `-EINVAL` → prep（`off != 0 或 addr != 0` → `-EINVAL`；`splice_flags & ~(0xF｜0x80000000)` → `-EINVAL`）→ out fd 解析 → in fd 解析（`-EBADF`）→ 种类（入读端/出写端，否则 `-EINVAL`；同一管道 `-EINVAL`）→ `len==0` → 0 → 搬运（0/正数/`-EPIPE`/`-EAGAIN`）。
10. `buf_index`/`rw_flags`（`TEE`）对这两个 opcode 不校验（WSL 实测忽略）；`splice_fd_in@44` 对两个 opcode 都是入端 fd / 固定槽号。
11. 不新增系统调用号、不改号表；不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量 `ci_gate`/`coverage_gate`（留长期目标收尾统一跑）。
12. 旧 `T54 E`/`T55 H`/`T57 H` 段 probe keep 集在本批订正为 28 位（加 30/33），`T57 H` 中 op30/op33 仍为 0 的旧断言订正为 1。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t58` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. `SPLICE` 管道→管道成功面：写入 2 字节后 `len=2, off_in=-1(NULL), off_out=-1(NULL)` 回 2、目标管道读出同内容；`splice_flags=0x9` 回 2；`user_data` 回显。
2. `SPLICE` 偏移数值语义面：真实文件 `off_in=5 len=4` 回 4 且内容为该偏移处；`off_in=-1`（NULL）用 OFD 偏移；memfd `off_in=2 len=4` 回 4 且内容为偏移 2 起 4 字节；`pipe→memfd off_out=3 len=2` 回 2 且 memfd 偏移 3 起被写入、其余字节不变。
3. `SPLICE` 错误面：`splice_flags=0x10` → `-EINVAL`；`off_in=-2` → `-EINVAL`；管道端带 `off_in=0`/`off_out=0` → `-ESPIPE`；file→memfd（无管道）→ `-EINVAL`；pipe→file → `-EROFS`；坏 out/坏 in → `-EBADF`；`len=0` 合法 fd → 0、`len=0` + 坏 fd → `-EBADF`（fd 先于 len）。
4. `SPLICE` prep 判序面：`ioprio=1` → `-EINVAL`（坏 fd 亦然）；坏 out + `splice_flags=0x10` → `-EINVAL`（prep 先于 fd）；`buf_index=1` 与 `rw_flags=1` 被忽略（正常搬 2）。
5. `SPLICE` 流动/边界面：源空且写端还在 → `-EAGAIN`（不带 NONBLOCK 亦 `-EAGAIN`）；源 EOF（写端全关）→ 0；目标满 → `-EAGAIN`；目标管道无读者 → `-EPIPE`；socketpair(SOCK_STREAM)→管道带数据 `off_in=-1` 搬 2（本层 T33/T23 语义）、`off_in=0` → `-EINVAL`。
6. `SPLICE` 固定文件槽：把管道读端注册槽 0、管道写端注册槽 1 后：out 普通 fd + in 槽 0（`splice_flags=0x80000000`）回 2；out 槽 1（`IOSQE_FIXED_FILE`）+ in 槽 0 回 2；未注册槽（in=5 或 out=5/999）→ `-EBADF`；in 用普通 fd 配 `FD_IN_FIXED` → `-EBADF`。
7. `TEE` 成功面：源管道 2 字节 `len=2` 回 2、目标管道读到同内容且源仍可读 2 字节（不消费）；`splice_flags=0x1/0x8/0xF` 均回 2；`buf_index=1` 忽略（回 2）；`off=0 addr=0` 合法。
8. `TEE` 错误/判序面：`off=1` / `addr=1` / `off=-1` / `addr=-1` → `-EINVAL`；坏 out + `off=1` → `-EINVAL`（prep 先于 fd）；`ioprio=1` → `-EINVAL`；`splice_flags=0x10` → `-EINVAL`；坏 out/坏 in → `-EBADF`；坏 in + `len=0` → `-EBADF`；同一管道 → `-EINVAL`；file 当 in 或 out → `-EINVAL`；`len=0`（空源）→ 0。
9. `TEE` 流动/边界面：空源且写端还在 → `-EAGAIN`；源 EOF → 0；目标无读者 → `-EPIPE`；目标满 → `-EAGAIN`；固定槽（out 槽 1 + in 槽 0，含 `FD_IN_FIXED`）回 2、未注册槽 → `-EBADF`。
10. `lx_uring_op_supported`：`REGISTER_PROBE` 对 op 30/33 标 1；既有 26 位（0/1/2/3/4/5/8/17/18/19/21/22/23/24/25/28/34/35/36/37/38/39/41/42/43/44）仍为 1；仍不支持位（6/11/20/40 等）为 0；`T54 E`/`T55 H`/`T57 H` 段循环订正为 28 位 keep 集合并断言 op30/op33 = 1。
11. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
    `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
12. 不得把 `off@8` 与 `addr@16` 互换或当成用户指针去解引用：`file→pipe off_in=5` 必须读出偏移 5 处内容（而非文件头），`off_in=-2` 必须 `-EINVAL`，`off_in=0` 在管道上必须 `-ESPIPE`（证明数值→NULL/-1 语义与管道偏移判定）。
13. 不得让 `SPLICE` 只 `return len` 空实现：目标管道必须真出现对应字节、memfd 偏移 3 起必须真被写入且原字节保留、源端对应消费。
14. 不得把 `SPLICE` 的 prep 校验挪到 fd 之后（坏 out + `splice_flags=0x10`/`ioprio=1` 必须 `-EINVAL`），也不得把 fd 解析挪到 len 之后（坏 fd + `len=0` 必须 `-EBADF`，而合法 fd + `len=0` 必须 0）。
15. `TEE` 必须真复制且不消费源：目标必须读到字节、源端读计数不变；同一管道必须 `-EINVAL` 不得自复制；`off/addr` 必须按「必须为 0」校验（`off=-1`/`addr=-1` 必须 `-EINVAL`，证明没照抄 SPLICE 的 -1=NULL 口径）。
16. 不得把 `TEE` 的 `splice_flags` 低位（0x1/0x4/0x8/0xF）判成 `-EINVAL`（WSL 实测接受并忽略），也不得放过 `0x10`。
17. 不得把 `SPLICE`/`TEE` 做成阻塞挂起或对 `-EPIPE`/`-EAGAIN` 只回 0：目标无读者必须 `-EPIPE`、源空（写端还在）必须 `-EAGAIN`、源 EOF 必须 0（三向差分）。
18. 不得把未实现的 opcode 标进 `lx_uring_op_supported`；不得改号表/碰 17 个 WIP 文件；syscall 版 `splice`/`tee` 既有宿主断言（T8/T33/T23）不得被本次重构改红。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：T58 实现（`lx_splice_core`/`lx_splice_sp_to_pipe`/`lx_tee_core` 快照化 + io_uring `SPLICE(30)`/`TEE(33)` + `lx_uring_op_supported` 28 位）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t58` 用例、main 接线、`T54 E`/`T55 H`/`T57 H` probe keep 集订正为 28 位。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
