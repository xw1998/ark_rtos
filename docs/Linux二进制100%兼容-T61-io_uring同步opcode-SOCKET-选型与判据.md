# T61：io_uring 同步 opcode 扩展：SOCKET（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T60 后本层 io_uring 已有 32 个同步 opcode 真实现（SELECT 档；默认档 31 个），但 `SOCKET(45)` 仍落 `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t61_probe.c`～`t61_probe6.c`
实测补齐 `SOCKET(45)` 的受限真实现：复用 syscall `socket(2)` 的受限语义（AF_INET + STREAM/DGRAM + proto 0），
叠加 io_uring 外壳规则（字段映射、prep 校验、1-based 固定槽安装、fi!=0 拒 CLOEXEC、net pending 重放）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426/427)`）：

| 用例 | WSL 6.18 实测 | 本层现状（T60） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`SOCKET=45` | 可用：probe `last_op=62`、op45 `flags=0x1`（SUPPORTED） | `res=-EINVAL` | **做成真实现（仅 SOCKET 档）** |
| `SOCKET` 字段：`fd@4`=domain、`off@8`=type、`len@24`=protocol、`file_index@44`=固定槽号 | `off=0x100000000\|STREAM`（fi=0/fi=1）均成功（低 32 位截断）；`off=0x80000000\|STREAM` → `-EINVAL`(22)（按 32 位有符号/无符号 ≥ SOCK_MAX） | `-EINVAL` | **同字段；`off` 取低 32 位作 type** |
| `SOCKET` `addr@16` / `rw_flags@28` / `buf_index@40` / `ioprio@2` 非 0 | 各自 `-EINVAL`(22)（坏 domain 配 `rw_flags=1` 仍 `-EINVAL`：prep 先于参数） | — | **同判序** |
| `SOCKET` `addr3@48` / `personality@42` | `addr3=1` 忽略成功；`personality=1` → `-EINVAL` | 本层全局 exec 未读 personality 字节（既有边界） | **addr3 忽略；personality 保持全局不检查（边界 4）** |
| `SOCKET` 非固定（`file_index=0`） | 返回普通 fd（新 fd 号）；`type\|SOCK_CLOEXEC` → fd 带 FD_CLOEXEC；`type\|SOCK_NONBLOCK` → O_NONBLOCK | — | **同** |
| `SOCKET` 固定槽号 `file_index` | **1-based**：`REGISTER_FILES(nr=4)` 后 fi=1..4 均成功（res=0，装入槽 0..3；FIXED_FD_INSTALL 提取 slot0..3 均得 socket）；fi=5/999 → `-EINVAL`；fi=0xFFFFFFFF → `-ENFILE`(23)；无注册表 fi=1 → `-ENXIO`(6) | — | **同：1-based；无表 -ENXIO、越界 -EINVAL、ALLOC(0xFFFFFFFF) -ENFILE** |
| `SOCKET` 覆盖已占用固定槽 | 成功（返回 0，槽里换成新 socket，提取得到新句柄） | — | **同：ff_clear 旧槽后装新槽** |
| `SOCKET` `fi!=0` 且 `type\|SOCK_CLOEXEC` | 一律 `-EINVAL`(22)：无表、有表、oob(fi=9)、domain=999、type=99 都 `-EINVAL`（先于 type 范围/domain/表） | — | **同判序** |
| `SOCKET` `fi!=0` 且 `type\|SOCK_NONBLOCK` | 成功（fi=1 → 0，提取出 fd 共享 OFD 带 O_NONBLOCK）；`NONBLOCK\|CLOEXEC` → `-EINVAL` | — | **同** |
| `SOCKET` type 范围/高位 | `STREAM\|0x10`、`STREAM\|0x200000`、`STREAM\|0x400000`、`STREAM\|0x40000000`、`STREAM\|0x80000000`、`type=99`（含 domain=999）→ `-EINVAL`(22)（type 范围先于 domain） | 本层 socket(2) 现有判序 domain 先于 type | **同：type 范围先于 domain（两侧入口一致）** |
| `SOCKET` domain | `AF_UNIX` → 成功；`domain=999` / `-1` → `-EAFNOSUPPORT`(97)；`domain=999` + `fi=5`(oob) 仍 `-EAFNOSUPPORT`（domain 先于表） | 仅 AF_INET | **仅 AF_INET；其余 `-EAFNOSUPPORT`（边界 2）** |
| `SOCKET` type 支持 | `AF_INET type=0/4` → `-ESOCKTNOSUPPORT`(94)；`AF_UNIX type=5` 成功（WSL 支持 AF_UNIX SEQPACKET） | AF_INET 仅 STREAM/DGRAM | **AF_INET 非 STREAM/DGRAM → `-ESOCKTNOSUPPORT`；判序在 domain 之后、表之前** |
| `SOCKET` proto | `AF_INET STREAM proto=1` → `-EPROTONOSUPPORT`(93)（fi=1/oob/无表均 -93，proto 先于表）；`proto=6` 成功；`AF_UNIX proto=1` 成功 | proto != 0 拒 | **保持 proto != 0 → `-EPROTONOSUPPORT`（边界 2）** |
| `SOCKET` `IOSQE_FIXED_FILE` | `flags=FIXED` + fi=0 / fi=1(有表) 均成功（FIXED 位被忽略） | 本层全局只认 FIXED 位 | **op45 忽略 FIXED 位；其余 SQE flags 全局口径不变（边界 5）** |
| `SOCKET` 提取：`FIXED_FD_INSTALL(54)` | `flags=FIXED`、`fd=slot`、`off=0` → 新 fd 带 FD_CLOEXEC；`rw_flags=1`（NO_CLOEXEC）→ 不带；slot 越界 → `-EBADF` | T59 已实现 | **复用 T59 既有实现，无改动** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `SOCKET(45)` 一个同步 opcode，且只在 `ARKRTOS_USE_LINUX_SOCKET == 1` 档编译：
   SOCKET 档（socket/64/combo/sigio_socket/sigio_64）`lx_uring_op_supported` 多标 45（由 32 位变 33 位）；
   default/fork/sigio 三档 op45 仍为 0（SQE 落 `res=-EINVAL`）。
2. 地址族/类型/协议覆盖沿用 syscall `socket(2)` 既有受限语义：只认 `AF_INET` + `STREAM`/`DGRAM` + `proto == 0`；
   WSL 支持 `AF_UNIX`/`AF_INET6`/`AF_NETLINK`、`AF_UNIX` 的 DGRAM/SEQPACKET、`AF_INET proto=6` 等，本层分别回
   `-EAFNOSUPPORT` / `-ESOCKTNOSUPPORT` / `-EPROTONOSUPPORT`（不声称与 Linux 完整 socket 面一致）。
3. 判序按 WSL 实测钉住：prep 字段（`ioprio`/`rw_flags`/`addr`/`buf_index` 非 0）→ `-EINVAL`；
   `fi != 0 && (type & SOCK_CLOEXEC)` → `-EINVAL`（先于 type 范围/domain/表）；
   type 掩掉 `NONBLOCK|CLOEXEC` 后 `>= LX_SOCK_MAX` → `-EINVAL`；domain != AF_INET → `-EAFNOSUPPORT`；
   type 非 STREAM/DGRAM → `-ESOCKTNOSUPPORT`；proto != 0 → `-EPROTONOSUPPORT`；
   `fi == 0xFFFFFFFF` → `-ENFILE`；表：未注册 `ff_n==0` → `-ENXIO`，`fi > ff_n` → `-EINVAL`；最后才建 socket。
   注：WSL 上 `AF_UNIX + SEQPACKET` 属“支持的 type”，故无表 `fi=1 type=5(AF_UNIX)` 落 `-ENXIO`；
   本层 `AF_UNIX` 不支持先落 `-EAFNOSUPPORT`，属边界 2 的地址族覆盖差异。
4. 字段映射：`fd@4`=domain、`off@8` 低 32 位=type（高位截断，实测一致）、`len@24`=protocol、
   `file_index@44`=固定槽号（1-based）；`addr3@48` 忽略；`personality@42` 本层全局未检查（既有边界，不动）。
5. SQE flags 沿本层全局口径：只认 `IOSQE_FIXED_FILE(0x1)`，其余位一律 `-EINVAL`；op45 对 FIXED 位按 WSL 实测忽略
   （fi=0 仍回普通 fd，fi!=0 仍按固定槽安装）。
6. 固定槽安装成功回 `res=0`（不是 fd 号）；非固定（`fi=0`）回新 fd 号，FD_CLOEXEC/O_NONBLOCK 由 type 标志决定；
   固定槽安装的 type 不能带 `SOCK_CLOEXEC`（WSL `-EINVAL`，本层同）；覆盖已占用槽成功（旧槽按 `lx_uring_ff_clear` 归还）。
7. 同步内联：op45 不建异步等待，socket 创建走 net 服务 `ARKRTOS_NET_SUB_SOCKET`；net 返回 `EPENDING`/`EBUSY` 时
   `lx_sock_submit` 返回 `LX_RET_RETRY`，`lx_uring_enter` 检测到 retry 后不写 CQE、不推进该 SQE 的 `sq_head`
   （前 i 个已完成项照常写回 cq_tail 并推进 `sq_head+i`），整个 enter 返回 `LX_RET_RETRY` 由 SVC 重放；
   无重放端口（宿主 `g_restart_rc=-1`）如实回 `-EAGAIN` 进 CQE。
8. 固定槽里的 socket 生命周期沿用既有对象层限制（T52/T59 既有边界，本批不改）：`lx_sock_refs` 只扫进程 fd 表、
   看不到固定槽引用；`lx_uring_ff_clear`/`lx_scm_ref_dec` 对 `LX_FD_SOCKET` 不发 net CLOSE（net 句柄不回收）；
   `FIXED_FD_INSTALL` 提取出的 fd 关掉时可能被当作最后一份发 net CLOSE。
9. 失败路径不消耗进程 fd 槽、不额外发 net 请求：表/槽检查先于建 socket；创建中 submit 失败/重放失败不会留下
   已占 fd 槽（与 syscall socket(2) 相同）。
10. 不改系统调用号表、不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量 `ci_gate`/`coverage_gate`
    （留长期目标收尾统一跑，覆盖率基线 97.60 不改、禁 `--update`）。
11. 旧 `T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` 段 probe keep 集在本批订正为 33 位（SOCKET 档加 45）。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t61` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. `fi=0` 成功面：`AF_INET/STREAM` → `res` 为新 fd（`>=3`）、`user_data` 回显；`g_net_arg[0]==T_SOCK_STREAM`（去掉标志位）、`g_net_opn[SUB_SOCKET]==1`；fd 可用 `getsockname` 经 net mock 验证 handle（`g_net_arg[0]==g_net_handle`）；`F_GETFD==0`；带 `SOCK_CLOEXEC` 的 fd `F_GETFD==FD_CLOEXEC`；带 `SOCK_NONBLOCK` 的 fd `F_GETFL` 含 `O_NONBLOCK`。
2. 固定槽安装：`REGISTER_FILES nr=4`（全 `-1`）后 `fi=1..4` STREAM 均 `res=0`、`user_data` 回显；`fi=0xFFFFFFFF` → `-ENFILE`；`fi=5`/`999` → `-EINVAL`；`fi=1` 覆盖已占用槽 → `0`；成功后临时进程 fd 槽已回收（随后 `fi=0` 创建拿到预期最小 fd 号）；`fi=1` 带 `SOCK_NONBLOCK` → `0`。
3. 固定槽提取：`fi=1` 安装（`g_net_handle=11`）后 `FIXED_FD_INSTALL(54)`（`flags=FIXED`、`fd=0`、`off=0`）→ 新 fd 且 `F_GETFD==FD_CLOEXEC`；`rw_flags=1`（NO_CLOEXEC）→ `F_GETFD==0`；提取 fd 的 `getsockname` 的 `g_net_arg[0]==11`；覆盖槽（`g_net_handle=12`）后再提取得到 `12`。
4. 错误面：无表 `fi=1` STREAM → `-ENXIO`；有表 `fi=5`/`999` → `-EINVAL`；`fi=0xFFFFFFFF` → `-ENFILE`（有表/无表）；`fi!=0` 且 `SOCK_CLOEXEC` → `-EINVAL`（有表、无表、`domain=999`、`type=99`、`fi=9` 皆 `-EINVAL`）。
5. prep 字段闸门：`ioprio=1`、`rw_flags=1`、`buf_index=1`、`addr=1` 各自 → `-EINVAL`（配 `domain=999` 的 `rw_flags=1` 仍 `-EINVAL`：prep 先于参数）；`addr3=1` 被忽略（`fi=0` 仍成功）。
6. 判序与截断：`domain=999 type=99` → `-EINVAL`（type 范围先于 domain）；`domain=999 STREAM` → `-EAFNOSUPPORT`；`domain=999 STREAM fi=5`（有表）→ `-EAFNOSUPPORT`（domain 先于表）；`AF_UNIX` → `-EAFNOSUPPORT`；`AF_INET type=0/4/5/6` → `-ESOCKTNOSUPPORT`；`AF_INET STREAM proto=1/6` → `-EPROTONOSUPPORT`；`STREAM|0x10` → `-EINVAL`；`off=0x100000000|STREAM` 成功（高位截断）；`off=0x80000000|STREAM` → `-EINVAL`；参数/槽失败后不耗 fd（随后成功创建得到预期最小 fd 号）。
7. `IOSQE_FIXED_FILE` 忽略：`flags=FIXED` + `fi=0` → 成功返回普通 fd；`flags=FIXED` + `fi=1`（有表）→ `0`。
8. net pending 重放：`g_restart_rc=0`、`g_net_pending=1`、`g_net_handle=21`；第一次 `io_uring_enter` 推进提交后 `c->ret_written==0`（未进 CQE、`sq_head` 未推进当前 SQE、CQ 无新条目），`g_block_calls==1`；重放同一 enter 后 CQE `res` 为新 fd、`user_data` 回显、`g_net_opn[SUB_SOCKET]==2`、`g_block_calls==1`，fd 的 `getsockname` handle==21；另测 `g_restart_rc=-1` + `g_net_pending=1` → CQE `res=-EAGAIN`（无重放端口如实报错）。
9. probe 支持位：SOCKET 档 `REGISTER_PROBE` op45=1、op29=1（同时开 SELECT）、op6/11/40=0；`T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` 五处 keep 集订正为 33 位并断言 op45=1；非 SOCKET 档 op45=0。
10. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
    `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
11. 不得只回 0 不真装槽：`fi=1` 后必须能用 `FIXED_FD_INSTALL` 提取并 `getsockname` 验到安装时的 net handle；覆盖槽后必须验到新 handle；`fi=0` 返回的 fd 必须可被 `fcntl`/`getsockname` 使用。
12. 不得忽略 prep 字段：`addr`/`rw_flags`/`buf_index`/`ioprio` 非 0 必须 `-EINVAL`（坏 domain 配 `rw_flags=1` 仍 `-EINVAL`）。
13. 不得颠倒 CLOEXEC 判序：`fi!=0` + `SOCK_CLOEXEC` 在无表/有表/oob/`domain=999`/`type=99` 下都必须 `-EINVAL`。
14. 不得颠倒 type 范围与 domain：`domain=999 type=99` → `-EINVAL`；`domain=999 STREAM` → `-EAFNOSUPPORT`；`domain=999 STREAM fi=5` → `-EAFNOSUPPORT`。
15. 不得一刀切错误码：`AF_UNIX` → `-EAFNOSUPPORT` 而非 `-ESOCKTNOSUPPORT`；`AF_INET type=5` → `-ESOCKTNOSUPPORT` 而非 `-EAFNOSUPPORT`；`proto=1` → `-EPROTONOSUPPORT` 而非 `-EINVAL`。
16. 不得在错误槽路径建 socket 或漏回收 fd：`fi=5`/`999`/`0xFFFFFFFF`/校验失败不能增加 `g_net_calls`；成功安装固定槽后进程 fd 槽必须回到空闲（后续创建得到最小可用 fd 号）。
17. 不得丢失 retry 语义：net pending 时 `LX_RET_RETRY` 不能被当 CQE.res 写出去、不能写 CQE；重放后 net 请求总数恰为 2（登记+取结果），不得重复建两个 socket/丢 user_data。
18. 不得改红既有 syscall socket 断言：`t_socket`（判序、重放、EIO、dup/close 等）与 `t_socketpair` 既有断言 0 failed。
19. 不得在非 SOCKET 档露出 op45 或引入编译告警：default 档 probe op45=0；`warn_gate` OK；不改号表/不碰 17 个 WIP 文件。
20. 不得悄悄清标志：`type|SOCK_CLOEXEC`（fi=0）fd 必须带 `FD_CLOEXEC`、`type|SOCK_NONBLOCK`（fi=0）fd 必须带 `O_NONBLOCK`；`fi!=0` 带 `SOCK_CLOEXEC` 必须 `-EINVAL` 而不是清掉标志后成功。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_URING_OP_SOCKET(45)` 常量；抽 `lx_sock_validate`/`lx_sock_create_core` 复用 syscall socket(2) 语义并把 type 范围判序前置到 domain 之前；`lx_uring_op_supported`（SOCKET 档加 op45）；`lx_uring_exec` 的 `SOCKET(45)` case（prep 校验、CLOEXEC×fi、参数/表/槽校验、创建并安装固定槽、fi=0 回 fd）；`lx_uring_enter` 的 `LX_RET_RETRY` 处理。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t61` 用例、main 接线、`T54 E`/`T55 H`/`T57 H`/`T58 J`/`T59 H` probe keep 集订正为 33 位并断言 op45=1。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
