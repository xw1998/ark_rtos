# T68：io_uring 异步族核心：ASYNC_CANCEL（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T67 后本层 io_uring 已有 45 个 opcode（SELECT 档）/ 33 位（无 SELECT）与惰性扫描的 pending timeout/poll 表，
但异步族取消核心 `ASYNC_CANCEL(14)` 仍落 `res=-EINVAL`（probe 位为 0）。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t68_probe.c`～`t68_probe3.c`
实测补齐 `ASYNC_CANCEL(14)` 的受限真实现：取消本层两张 pending 表（timeout 表与 SELECT 档 poll 表）中的条目，
叠加 WSL 实测的 `cancel_flags@28` 掩码（`ALL/FD/ANY/FD_FIXED/USERDATA/OP`）、`opcode` 读 `len@24`（低 8 位）、
`off`/`splice_fd_in` 闸门、`FD` 键复用 `lx_uring_pick_file`（含固定文件表）、`ALL/ANY` 多条取消与多条追加 CQE、
以及诚实边界。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`；`IORING_REGISTER_PROBE`：
`last_op=62 ops_len=63`，opcode 14（ASYNC_CANCEL）与 opcode 15（LINK_TIMEOUT）supported 位均=1）：

| 用例 | WSL 6.18 实测 | 本层现状（T67） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`ASYNC_CANCEL=14` | 头文件枚举与 probe 确认 op14 supported=1 | `res=-EINVAL`、probe 位 0 | **做成受限真实现，八档全编入（不依赖 SELECT/SOCKET）：probe 都无 33→34、仅 SELECT 36→37、仅 SOCKET 42→43、SELECT+SOCKET 45→46** |
| 取消字段布局 | `addr@16`=目标 `user_data`（默认 ud 键）；`fd@4`=目标 fd（`FD` 位时）；`cancel_flags` 在 `rw_flags@28`；`len@24`=opcode（`OP` 位时，1B 截断）；`off@8` 非 0 → `-EINVAL`；`splice_fd_in/file_index@44` 非 0 → `-EINVAL`；`ioprio@2`/`personality@42` 非 0 → `-EINVAL`；`buf_index@40`/`addr3@48` 忽略；`len` 在非 `OP` 时忽略（len=12345 仍正常匹配） | 无 | **同：off/splice_fd_in/ioprio/personality 非 0 → `-EINVAL`；buf_index/addr3 忽略；`len` 仅 OP 位用（取低 8 位），否则忽略** |
| `cancel_flags@28` 掩码与互斥 | 单 bit 实测：`ALL=0x1` 接受、`FD=0x2` 接受、`ANY=0x4` 接受、`FD_FIXED=0x8` 接受、`USERDATA=0x10` 接受、`OP=0x20` 接受；`0x40/0x80/0x100/…` → `-EINVAL`；组合：`FD\|ANY(0x6)` → `-EINVAL`、`OP\|ANY(0x24)` → `-EINVAL`、`ANY\|USERDATA(0x14)` 接受、`ALL\|USERDATA(0x11)` 接受、`FD\|OP(0x22)` 接受、`FD\|OP\|ALL` 接受、`ALL\|FD\|ANY` 等含互斥位 → `-EINVAL` | 无 | **同：合法掩码 `0x3F`（ALL\|FD\|ANY\|FD_FIXED\|USERDATA\|OP），其它位 `-EINVAL`；`FD&ANY` 与 `OP&ANY` 组合 `-EINVAL`；其余组合接受** |
| 键选择与匹配规则 | 无 FD/OP 位时默认按 `user_data == addr` 匹配；`USERDATA` 位与 FD/OP 并用时两者都要匹配（OP\|USERDATA 错 ud → `-ENOENT`、对 ud 命中）；`FD` 按文件匹配（仅持有文件的 pending 请求，如 POLL_ADD；timeout 无文件不匹配）；`OP` 按 opcode 匹配（opcode 读 `len@24` 低 8 位：len=11 命中 TIMEOUT、len=6 命中 POLL_ADD；len=0x10b 截断后仍命中 TIMEOUT）；`ANY` 忽略一切键匹配全部 pending | 无 | **同：键 = 默认 ud；`USERDATA` 与 FD/OP 叠加须同时满足；`FD` 只匹配 poll 表条目（timeout 无文件）；`OP` 比对条目 opcode（TIMEOUT=11、POLL_ADD=6，opcode=`len & 0xFF`）；`ANY` 匹配全部** |
| `FD` 键解析与固定文件表 | `FD` 时先解析 fd：普通 fd 坏/不存在 → `-EBADF(9)`；`FD_FIXED` 或 SQE `IOSQE_FIXED_FILE` 时按固定文件表槽解析（未注册表/空槽 → `-EBADF`）；已注册槽 0 指向 `pfd[0]` 时可匹配普通提交的 poll 或固定槽提交的 poll（按 struct file 同一性）；不设 `FD` 位时 `FD_FIXED`/`IOSQE_FIXED_FILE` 忽略；`FD` 坏 fd 先于匹配返回 `-EBADF` | 无 | **同：`FD` 位先解析（`use_fixed = FD_FIXED 位 \|\| IOSQE_FIXED_FILE`），走 `lx_uring_pick_file` 失败 → `-EBADF`；匹配按打开文件描述身份（`ofd` 相同）比对本层 poll 条目的 fd；无 `FD` 位时 `FD_FIXED`/FIXED_FILE 忽略** |
| 单条取消结果 | 默认/`USERDATA`/`OP`/`FD` 不带 `ALL`：命中一条 → 取消请求 CQE `res=0`，随后目标请求 CQE `res=-ECANCELED(-125)` flags=0（同目标 ud）；无命中 → `-ENOENT(-2)`；重复匹配同 ud 两条 pending 时，不带 ALL 每次只取消一条（逐次取消） | 无 | **同：无 `ALL`/`ANY` 时最多取消一条，主 CQE `res=0` + 追加目标 `res=-125`；无命中 `-ENOENT`；序为扫描序第一条** |
| `ALL` / `ANY` 多条取消 | `ALL`：取消所有匹配条目，主 CQE `res=命中条数`（0 条也回 0，不是 `-ENOENT`），每条目标写一条 `res=-125`；`ANY`：忽略键匹配全部 pending，行为同 ALL（也回条数、0 条回 0），`ALL\|ANY` 相同；两条同 ud timeout 被 `ALL` 一次取消 2 条；两条不同 ud timeout 被 `ANY` 一次取消 2 条；`ANY` 混合 timeout+poll 时目标 CQE 顺序为 poll 先 timeout 后 | 无 | **同：`ALL` 或 `ANY` 时取消所有匹配，主 CQE `res=命中条数`（0 回 0），每条目标追加 `res=-125`；扫描序 poll 表先、timeout 表后；无 `ALL`/`ANY` 时命中一条回 0、无命中 `-ENOENT`** |
| SQE flags | `IOSQE_FIXED_FILE(0x1)` 接受（`FD` 位时参与固定槽解析）；`IOSQE_IO_LINK(0x4)` 接受忽略链语义；未知位 `0x80` → `-EINVAL` | 既有顶层只放行部分 opcode 的 IO_LINK | **同：op14 放行 FIXED_FILE\|IO_LINK，未知位 `-EINVAL`（顶层校验）** |
| 取消后目标不再产生 CQE | 取消挂起 TIMEOUT（60ms）后等 120ms 无到期 CQE；取消 pending poll 后再 enter 无 CQE；已自然到期（40ms 后）再取消 → `-ENOENT`；取消自身 ud → `-ENOENT` | 无 | **同：取消即清条目，之后扫描不再产生 CQE；已到期/已取消后再取消查不到 → `-ENOENT`；取消自身（未登记前）查不到** |
| 编译告警/档位 | — | — | **八档全编入（不依赖 SELECT/SOCKET）：都无 33→34 位、仅 SELECT 36→37 位、仅 SOCKET 42→43 位、SELECT+SOCKET 45→46 位** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `ASYNC_CANCEL(14)` 一个 opcode，八档全编入：probe 都无 33→34 位、仅 SELECT 36→37 位、
   仅 SOCKET 42→43 位、SELECT+SOCKET 45→46 位；`LINK_TIMEOUT(15)`/`PROVIDE_BUFFERS(31)`/`MSG_RING(58)` 等异步 opcode 仍为 0。
2. **本层可取消的对象只有两张 pending 表里的条目**：T67 的 timeout 表（16 槽，`TIMEOUT` 挂起/多-shot）与
   T66 的 poll 表（SELECT 档，16 槽，`POLL_ADD` 挂起/multi）。本层没有真正的后台运行中请求（无 io-wq），
   因此不存在“取消正在执行的请求”/“取消 net pending 重放”路径；同步内联完成的 opcode 已产生 CQE，取消回报 `-ENOENT`。
3. `FD` 键匹配：本层 poll 表条目只记 fd 号、不持有文件引用（T66 边界），匹配时按条目 fd 当前解析出的
   打开文件描述号（`ofd`）与取消请求解析出的 `ofd` 比较；因此条目 fd 已被关闭/复用后 `FD` 取消可能查不到
   （返回 `-ENOENT` 或按新 fd 误判）；固定文件表槽（`FD_FIXED` 或 `IOSQE_FIXED_FILE`）与普通 fd 指向同一 `ofd` 时可互相匹配；
   timeout 条目无文件，永不匹配 `FD`。
4. `OP` 键：opcode 取 `len@24` 的低 8 位（与内核对 `u8 opcode` 字段赋值截断一致，实测 `len=0x10b` 与 11 等价）；
   本层只可能匹配 `LX_URING_OP_TIMEOUT(11)` 与 `LX_URING_OP_POLL_ADD(6)`（SELECT 档）两种 pending 条目。
5. 多条取消（`ALL`/`ANY`）的追加 CQE：本层新增每环 `xcqe[32]`（16 timeout+16 poll 上限），按扫描序写：
   SELECT 档先 poll 表后 timeout 表（对齐 WSL 混合取消实测顺序），无 SELECT 档只有 timeout 表；
   主机 CQE `res=命中条数` 之后逐条写目标 `res=-ECANCELED(-125) flags=0`，每条各自做 CQ 满/overflow 计数与 `lx_uring_notify`。
6. 命中序：默认无 `ALL`/`ANY` 时按扫描序取第一条匹配（SELECT 档 poll 表槽升序先、timeout 表槽升序后）；
   `ALL`/`ANY` 按同一序逐条取消并写追加 CQE。WSL 中同 ud 两条 pending 的先后未作为断言依赖，本层定义扫描序并固定。
7. 取消 `MULTISHOT` timeout/poll 条目后条目立即清除，之后不再产生复报 CQE；取消的是整个 multi 条目，不是只停下一次。
8. prep 闸门：`off!=0`、`splice_fd_in/file_index@44!=0`、`ioprio!=0`、`personality!=0` → `-EINVAL`（对齐 WSL 实测）；
   `buf_index@40`、`addr3@48` 忽略；非 `OP` 位时 `len@24` 忽略（实测 len=12345 正常生效）；SQE flags 未知位 `-EINVAL`，
   `IOSQE_FIXED_FILE` 与 `IOSQE_IO_LINK` 接受（`IO_LINK` 链语义忽略，本层同步逐条执行，与 T65～T67 同口径）。
9. `ANY` 忽略一切键（含 `USERDATA`）并取消全部 pending（含 `ALL`/`ANY` 都不带也全部取消并回条数），对齐 WSL 实测；
   `FD&ANY`/`OP&ANY` 互斥 prep 返回 `-EINVAL`；`ANY|USERDATA(0x14)` 接受（USERDATA 位对 ANY 无效果）。
10. 结果口径：非 `ALL` 非 `ANY` 命中一条回 `0`、无命中 `-ENOENT`；`ALL`/`ANY` 回命中条数（可为 0）；
    `FD` 位解析失败 `-EBADF` 先于匹配；未知 `cancel_flags`（`~0x3F`）`-EINVAL` 先于 `FD` 解析。
11. 与既有表共享：取消 timeout 条目清除 5 字段（同 TIMEOUT_REMOVE），取消 poll 条目清除 7 字段（同 POLL_REMOVE 删除路径）；
    ring 关闭/reset 时随 `lx_uring_clear_tables` 清空 `xcqe_n`/`xcqe`；fork 不继承（对象类 fd 同既有口径）。
12. 旧 `T52`/`T54 E`/`T55 H`/`T56 H`/`T57 H`/`T58 J`/`T59 H`/`T61 G`/`T63 A`/`T64 A`/`T65 A`/`T66 A`/`T67 A` 段 probe keep 集与
    计数在本批订正（八档全部加 op14 位，计数 33/36/42/45→34/37/43/46）；不改系统调用号表、不触碰 17 个用户 WIP 文件；
    本批按用户指示不跑全量 `ci_gate`/`coverage_gate`（留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t68` 经 `io_uring_setup`/`io_uring_enter` 入口断言，八档全编入）：
1. probe 与档位：八档 `REGISTER_PROBE` op14(ASYNC_CANCEL)=1；都无 34 位、仅 SELECT 37 位、仅 SOCKET 43 位、SELECT+SOCKET 46 位为 1；
   旧 T52/T54 E/T55 H/T56 H/T57 H/T58 J/T59 H/T61 G/T63 A/T64 A/T65 A/T66 A/T67 A keep 集与计数同步订正为 34/37/43/46 并断言 op14=1。
2. 单条 ud 取消面：挂起 TIMEOUT（相对 5s，ud=0x100）→ `ASYNC_CANCEL(addr=0x100, flags=0, ud=0x200)` →
   两条 CQE：第 1 条 `res==0 flags==0 ud==0x200`，第 2 条 `res==-125 flags==0 ud==0x100`；再 enter 无 CQE；取消后等 ≥120ms 无到期 CQE。
3. 无命中/已生效面：`ASYNC_CANCEL(addr=0x999)` → 单条 `res==-ENOENT(-2)`；已自然到期（相对 30ms 等 60ms）后取消 → `-ENOENT`；
   取消自身 ud → `-ENOENT`；`ALL(0x1)` 无命中 → `res==0`。
4. 闸门/判序面：`off=1`/`splice_fd_in=1`/`ioprio=1`/`personality=1` → `-EINVAL`；`len=12345`（非 OP）接受正常匹配；
   `buf_index=1`/`addr3=1` 接受（忽略）；`cancel_flags` 非法位 `0x40`/`0x80`/`0x100`/`0x3f+` → `-EINVAL`；
   `FD|ANY(0x6)`/`OP|ANY(0x24)`/`FD|ANY|ALL` 等互斥组合 → `-EINVAL`；合法组合 `ANY|USERDATA(0x14)`/`ALL|USERDATA(0x11)` 接受；
   SQE flags `0x80` → `-EINVAL`；`IOSQE_FIXED_FILE` 与 `IOSQE_IO_LINK` 接受。
5. `FD` 取消面：挂起 `POLL_ADD`（管道读端 fd，ud=0x400）→ `ASYNC_CANCEL(flags=FD, fd=读端, ud=0x401)` →
   主 `res==0` + 目标 `res==-125 ud==0x400`；对端 fd（合法但无匹配）→ `-ENOENT`；坏 fd → `-EBADF`；
   `FD` 对 TIMEOUT（fd=-1 或有效 fd）→ `-EBADF`（-1）或无匹配 `-ENOENT`（合法 fd）；
   `FD|ALL` 对同一 fd 两条 pending poll → 主 `res==2` + 两条 `res==-125`；
   `FD` 无 ALL 对同 fd 两条 pending 每次只取消一条（两次各回 0）。
6. `FD_FIXED`/固定文件表面：`REGISTER_FILES` 注册 `fds[0]=管道读端`；固定槽提交的 `POLL_ADD` 或普通 fd 提交的 `POLL_ADD`
   可被 `FD|FD_FIXED(fd=0)`（或 `FD` + `IOSQE_FIXED_FILE`）取消（按 `ofd` 同一性）；未注册固定表时 `FD|FD_FIXED` → `-EBADF`；
   不设 `FD` 位的 `FD_FIXED` 或 `IOSQE_FIXED_FILE` 忽略（按 ud 键正常匹配）。
7. `OP` 键面：挂起 TIMEOUT（opcode 11）→ `ASYNC_CANCEL(flags=OP, len=11)` 命中（主 0 + 目标 -125）；
   `len=0x10b`（低 8 位=11）同样命中；`len=6`（POLL_ADD）不命中 → `-ENOENT`；`OP|ALL, len=11` 对两条 TIMEOUT → 主 `res==2` + 两条 -125；
   挂起 `POLL_ADD`（opcode 6）→ `OP|FD, fd=读端, len=6` 命中、`len=11` 不命中；
   `OP|USERDATA, len=11, addr=0x840` 命中、`addr=0x999` → `-ENOENT`。
8. `ALL`/`ANY` 面：同 ud 两条 TIMEOUT：`ALL` 一次取消 2 条（主 `res==2` + 2 条 -125），不带 ALL 两次各取消一条（各主 0 + 1 条 -125）、第三次 `-ENOENT`；
   不同 ud 两条 TIMEOUT：`ALL` + 指定 ud 只取消匹配的那 1 条（主 `res==1`）；`ANY(0x4)` 取消全部 pending（主 `res==2`），之后 `ANY` 无 pending 主 `res==0`；
   `ANY` 取消一条 TIMEOUT + 一条 POLL_ADD：主 `res==2`，追加 CQE 顺序 poll 目标先、timeout 目标后；
   `ALL` 无 ud 键（addr=0）不匹配非 0 ud 条目 → `res==0`。
9. 取消后不复活面：取消一个 60ms TIMEOUT 后等 120ms 再 enter 无任何 CQE；取消 MULTI timeout（相对 20ms）后等 ≥50ms 无复报 CQE；
   取消 MULTI poll 后再 enter 无 CQE；重复取消同 ud 第二次 `-ENOENT`。
10. 表清空与边界：连续挂起 16 条 TIMEOUT（表满）再取消其中 1 条后可再登记 1 条；`ALL` 取消全部 16 条返回 `res==16` 并写 16 条追加 CQE（不溢出 CQ；CQ 满按 overflow 记）；
    ring 关闭后表清空；八档宿主（default/socket/64/combo/fork/sigio/sigio_socket/sigio_64）0 failed；
    `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
11. 不得假取消/静默成功：命中必须产出主 CQE + 目标 `res==-125 flags==0` 追加 CQE（ud 正确），且目标条目确实清除（之后 enter/等待无 CQE）；
    查不到必须 `-ENOENT`（`ALL`/`ANY` 例外，回条数 0，按 WSL 实测），不得虚报命中条数。
12. 不得假命中：`OP` 必须比对 `len@24` 低 8 位（不是 addr、不是 off），`FD` 必须比对解析后的文件身份（不是裸 fd 号；
    固定槽与普通 fd 同 `ofd` 才能互相匹配），默认 ud 键必须比对 `user_data`，`USERDATA` 与 FD/OP 叠加时两者都满足才算命中。
13. 不得跳过闸门或颠倒判序：`off`/`splice_fd_in`/`ioprio`/`personality` 非 0 与非法 flags 必须 `-EINVAL`（不是 `-ENOENT`/`-EBADF`），
    `FD` 坏 fd/未注册固定槽必须 `-EBADF`（先于匹配），`FD&ANY`/`OP&ANY` 必须 `-EINVAL`。
14. 不得破坏既有 pending 表语义：取消后对应条目字段全部清零；`T66` POLL_ADD/POLL_REMOVE、`T67` TIMEOUT/TIMEOUT_REMOVE、
    `T53` GETEVENTS 重放与既有同步 opcode 断言 0 failed；取消追加 CQE 不覆盖主 CQE、不推进错 `sq_head`/`cq_tail`。
15. 不得引入编译告警或碰红线：八档与 `warn_gate` OK；不改系统调用号表、不碰 17 个 WIP 文件；不加假绿/跳过断言。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_ASYNC_CANCEL(14)` 与 `LX_URING_CANCEL_ALL(1)`/`FD(2)`/`ANY(4)`/
  `FD_FIXED(8)`/`USERDATA(0x10)`/`OP(0x20)`/`MASK(0x3F)`、`LX_URING_XCQE_MAX(32)` 常量；
  `lx_uring_xcqe_t` 与 `lx_uring_t` 的 `xcqe[32]`+`xcqe_n`、`lx_uring_clear_tables` 清空；
  `lx_uring_op_supported` 加 op14（八档全编入）；顶层 SQE flags 放行 `ASYNC_CANCEL` 的 IO_LINK；
  `lx_uring_exec` 的 ASYNC_CANCEL case（prep 闸门、FD 解析、键匹配、ALL/ANY、多条追加 CQE、命中序 poll 先 timeout 后）；
  `lx_uring_enter` 主 CQE 后写出 `xcqe[]`（各自 CQ 满/overflow 与 notify）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t68` 与 main 接线；旧 probe keep 集与各批 A 段计数订正为 34/37/43/46 并断言 op14。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
