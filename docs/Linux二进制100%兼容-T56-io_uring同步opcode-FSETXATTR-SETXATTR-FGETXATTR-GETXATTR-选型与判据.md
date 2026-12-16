# T56：io_uring 同步 opcode 扩展：FSETXATTR / SETXATTR / FGETXATTR / GETXATTR（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T4 已经把 xattr 族（`setxattr`/`lsetxattr`/`fsetxattr`/`getxattr`/`lgetxattr`/`fgetxattr`/`listxattr`/`flistxattr`/`removexattr`/`fremovexattr`）
做成进程内属性表真实现，但 io_uring 的四个 xattr 同步 opcode
`FSETXATTR(41)`/`SETXATTR(42)`/`FGETXATTR(43)`/`GETXATTR(44)` 仍落 SQE `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针
`t56_probe.c`～`t56_probe3.c` 实测，把四个 opcode 按 Linux SQE 字段布局与判序补真实现
（复用本层既有 `lx_xattr_set`/`lx_xattr_get` 属性表语义与路径归一/fd 取路径门面），
并接入 `lx_uring_op_supported()`。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426)`）：

| 用例 | WSL 6.18 实测 | 本层现状（T55） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`FSETXATTR=41`/`SETXATTR=42`/`FGETXATTR=43`/`GETXATTR=44` | 头文件与内核一致 | `-EINVAL` | **做成真实现** |
| `SETXATTR` 字段：`fd` 忽略、`off@8(addr2)`=value 指针、`addr@16`=name、`len@24`=size、`xattr_flags@28`=flags、`addr3@48`=path | 合法参数回 0；syscall `getxattr` 能读到刚写入的值 | `-EINVAL` | **做成真实现** |
| `FGETXATTR` 字段：`fd@4`=目标、`off(addr2)`=buf、`addr`=name、`len`=size、`addr3` 忽略 | 合法参数回 5 且 buf 内容为 `"hello"`；`file_index=3` 仍回 5（忽略） | `-EINVAL` | **做成真实现** |
| `FSETXATTR` 字段：`fd`=目标、`addr2`=value、`addr`=name、`len`=size、`flags@28` | 合法参数回 0；`addr3` 忽略 | `-EINVAL` | **做成真实现** |
| `FGETXATTR`/`GETXATTR` `xattr_flags != 0`（如 1） | `-EINVAL`(22)；先于 name 拷贝（nullname+flags=1 → `-EINVAL`）、先于 path（badpath+flags=1 → `-EINVAL`）、先于坏 fd（badfd+flags=1 → `-EINVAL`） | — | **同判序：flags 最先** |
| `SETXATTR`/`GETXATTR`（path 版）`IOSQE_FIXED_FILE` | `-EBADF`(9)：`getxattr FIXED+flags=1` → `-EBADF`、`setxattr FIXED+flags=3` → `-EBADF`、`getxattr FIXED+buf_index` → `-EBADF`（fixed 先于 flags，且先于一切参数） | — | **同判序：path 版入口先判 fixed** |
| `FSETXATTR`/`FGETXATTR`（fd 版）prep 先于 fd/fixed 解析 | `fsetxattr fixed+nullname` → `-EFAULT`(14)；`fsetxattr badfd+badflag` → `-EINVAL`(22)；`fsetxattr badfd+nullname` → `-EFAULT`(14)；`fgetxattr badfd+flags=1` → `-EINVAL`(22)；`fsetxattr FIXED_FILE 未注册+合法参数` → `-EBADF`(9)；`fgetxattr FIXED_FILE 未注册` → `-EBADF`(9) | — | **同判序：flags → name → size/值指针 → fd/fixed 解析** |
| `buf_index` 四者 | 忽略：`fsetxattr buf_index=1` → 0、`fgetxattr buf_index=1` → 5（与 T54/T55 不同，不要加 `-EINVAL`） | — | **忽略（不校验）** |
| `file_index` / path 版的 `fd` | 忽略：`fgetxattr file_index=3` → 5；`getxattr fd=999 path 版` → 3 | — | **忽略** |
| `SETXATTR` 未知 flags 高位 `0x80000000` | `-EINVAL`(22)（先于 name 拷贝：badflag+nullname → `-EINVAL`） | — | **同 errno** |
| `SETXATTR` `flags=3`（CREATE\|REPLACE） | WSL：缺失 → `-ENODATA`(61)、已存在 → `-EEXIST`(17) | 本层 T4 同置返回 `-EINVAL`（既有宿主断言） | **保持 T4 口径 `-EINVAL`，文档声明差异** |
| 空 name | WSL 6.18：set/get 均 `-ERANGE`(34) | 本层 T4 返回 `-EINVAL`（既有宿主断言） | **保持 T4 口径 `-EINVAL`，文档声明差异** |
| name 无 NUL（超过 `LX_XATTR_NAME_MAX=32` 缓冲） | Linux 满 `XATTR_NAME_MAX+1` → `-ERANGE` | 本层 `lx_copy_user_str` → `-ENAMETOOLONG` | **同本层口径 `-ENAMETOOLONG`** |
| `SETXATTR` `size=65537`（> Linux `XATTR_SIZE_MAX`） | `-E2BIG`(7) | 本层上限 `LX_XATTR_VAL_MAX=64`，>64 `-E2BIG` | **同 errno、上限不同** |
| `GETXATTR` 缺失 attr | `-ENODATA`(61)；缺失 + nullbuf → 仍 `-ENODATA`（先查存在） | `-ENODATA` | **同 errno** |
| `GETXATTR` `size=0` / nullbuf | 返回 vlen（实测 5/3） | 返回 vlen | **同** |
| `GETXATTR` `size < vlen` | `-ERANGE`(34) | `-ERANGE` | **同 errno** |
| `GETXATTR` `vlen>0` 且 `buf=0` | `-EFAULT`(14) | `-EFAULT` | **同 errno** |
| `SETXATTR` path=NULL | `-EFAULT`(14) | 本层 path 拷贝 → `-EFAULT` | **同 errno** |
| `SETXATTR` 不存在路径 | `-ENOENT`(2) | 本层属性表按路径串建键、不查 VFS，成功回 0 | **本层边界（属性表不依赖文件存在），文档声明** |
| `FSETXATTR`/`FGETXATTR` 非文件对象（pipe） | pipe set → `-EPERM`(-1)、pipe get → `-ENODATA`(-61) | 本层 `lx_xattr_fdpathof` 对非 FILE/DIR 统一 `-EOPNOTSUPP` | **保持 T4 口径 `-EOPNOTSUPP`，文档声明差异** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `FSETXATTR(41)`/`SETXATTR(42)`/`FGETXATTR(43)`/`GETXATTR(44)` 四个同步 opcode；
   其余 SQE opcode（`POLL_ADD`/`TIMEOUT`/`SENDMSG`/`SPLICE`/`TEE`/`SHUTDOWN` 等）仍 `res=-EINVAL`，
   `lx_uring_op_supported` 只多标这四位（由 20 位变 24 位）。
2. 复用 T4 进程内属性表：最多 8 条（满表 `-ENOSPC`），名字 ≤31 字节（`LX_XATTR_NAME_MAX=32` 含 NUL，
   Linux `XATTR_NAME_MAX=255`），值 ≤64 字节（`LX_XATTR_VAL_MAX=64`，Linux `XATTR_SIZE_MAX=64KiB`），
   按「归一后路径 + 名字」建键，**不落盘、reset 即丢**，不查路径是否在 VFS 上存在
   （Linux `SETXATTR` 不存在路径 `-ENOENT`、`GETXATTR` 不存在路径 `-ENODATA`；本层 `SETXATTR` 成功建键、
   `GETXATTR` 取决于表内有没有该键），不做命名空间/权限检查。
3. 与本层 T4 同源的口径差异（保持既有宿主断言不翻案，文档如实声明）：空 name 回 `-EINVAL`
   （Linux 6.18 回 `-ERANGE`）；`CREATE|REPLACE` 同置回 `-EINVAL`（Linux 缺失 `-ENODATA`/已存在 `-EEXIST`）；
   name 无 NUL 回 `-ENAMETOOLONG`（Linux `-ERANGE`）；值上限 64 字节 `-E2BIG`；
   非文件/目录 fd（含 memfd/pipe/socket）回 `-EOPNOTSUPP`（Linux pipe 上 set `-EPERM`、get `-ENODATA`）。
4. SQE 字段布局按 WSL 6.18 实测：`SETXATTR`/`GETXATTR`（path 版）`addr@16`=name、`off@8(addr2)`=value/buf、
   `len@24`=size、`xattr_flags@28`=flags、`addr3@48`=path、`fd@4` 忽略；`FSETXATTR`/`FGETXATTR`（fd 版）
   `fd@4`=目标、`addr`=name、`off(addr2)`=value/buf、`len`=size、`flags@28`、`addr3` 忽略。
5. 判序按 WSL 6.18 实测：未知 SQE flag 顶层 `-EINVAL`；path 版先判 `IOSQE_FIXED_FILE` → `-EBADF`
   （先于 flags/name/path）；GET flags 非 0 → `-EINVAL`（先于 name/path/fd）；SET 未知 flags 位
   （`~ (CREATE|REPLACE)`）→ `-EINVAL`（先于 name）；fd 版按 prep 顺序 flags → name →（SET 另加
   size>64 `-E2BIG` 与 size>0 且值指针 0 `-EFAULT`）→ 再解析 fd/fixed（坏 fd 或未注册 fixed 槽 `-EBADF`）。
   `buf_index` 四者**忽略**（对齐 WSL，不引入 T54/T55 的 `buf_index` 校验）；`file_index` 忽略；
   path 版忽略 `fd`。
6. fd 版支持 `IOSQE_FIXED_FILE` 与普通 fd 两种目标：固定文件走本层固定文件表（`lx_uring_pick_file`，
   未注册/越界 `-EBADF`），解析后仅 `LX_FD_FILE`/`LX_FD_DIR` 取路径（与 T4 `lx_xattr_fdpathof` 同口径），
   其余对象类型 `-EOPNOTSUPP`；path 版 path 仍走 `lx_copy_user_str(addr3)` + `lx_dirfd_check(AT_FDCWD, path, LX_PATH_MAX)`。
7. 仍同步内联完成、无原生异步工作队列；不新增系统调用号、不改号表、不触碰 17 个用户 WIP 文件；
   本批按用户指示不跑全量 `ci_gate`/`coverage_gate`（留长期目标收尾统一跑）。
8. 旧 `T55 H` 段 probe 循环的「20 个支持位」断言（`i<64` 其余必须为 0）在本批需订正为 24 位
   （`keep` 集合加 41/42/43/44），否则新标位必红；`T54 E` 段循环只遍历 `i<24`，不受影响。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t56` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. `SETXATTR`/`GETXATTR` 往返：`SETXATTR` 用 `fd=AT_FDCWD`(忽略)/`addr=name`/`addr2=value`/`addr3=path`/`len=5`/`flags=0`
   回 0 且 `user_data` 回显；随后 `GETXATTR` 同 name/path、`addr2=buf`、`len=5` 返回 5 且 buf 为 `"hello"`；
   `GETXATTR` `len=0`/`addr2=0` 返回 5（只要值存在）；`SETXATTR` 复写同一键回 0 且再读为新值。
2. `FSETXATTR`/`FGETXATTR`：用真实文件 fd（`g_fd` 既有的 `/mnt/ram/...` 或 memfd 之外的文件句柄）设值回 0、
   读回长度与内容；`file_index=3` 忽略（仍成功）；`addr3` 置非法值（如 0）忽略。
3. `GETXATTR`/`FGETXATTR` 参数错误：`flags=1` → `-EINVAL`（且 `name=NULL` 仍先 `-EINVAL`、坏 fd 仍先 `-EINVAL`）；
   缺失 attr → `-ENODATA`（缺失 + buf=0 仍 `-ENODATA`）；`len < vlen` → `-ERANGE`；`vlen>0` 且 `buf=0` → `-EFAULT`。
4. `SETXATTR`/`FSETXATTR` 参数错误：未知 flags（`0x80000000`）→ `-EINVAL`（且 `name=NULL` 仍先 `-EINVAL`）；
   `CREATE|REPLACE` 同置 → `-EINVAL`（本层 T4 口径）；`CREATE` 已存在 → `-EEXIST`；`REPLACE` 缺失 → `-ENODATA`；
   `len=65` → `-E2BIG`；`len=5` 且 `addr2=0` → `-EFAULT`；`name=NULL` → `-EFAULT`；空 name → `-EINVAL`；
   name 超 31 字节（无 NUL）→ `-ENAMETOOLONG`；`addr3=0`（path 版）→ `-EFAULT`；
   `addr3` 空串（path 版）→ `-ENOENT`（与 VFS 路径归一一致）。
5. `fixed`/`buf_index` 判序：`SETXATTR`/`GETXATTR` 带 `IOSQE_FIXED_FILE` → `-EBADF`
   （`GETXATTR` fixed+flags=1 仍 `-EBADF`；`SETXATTR` fixed+flags=3 仍 `-EBADF`）；
   `FSETXATTR`/`FGETXATTR` 坏 fd → `-EBADF`；fd 版 fixed 未注册槽 → `-EBADF`；
   fd 版 badfd+非法 flags → `-EINVAL`、badfd+nullname → `-EFAULT`（prep 先于 fd 解析）；
   fd 版 fixed+nullname → `-EFAULT`；四者 `buf_index=1` 均忽略（SET 回 0、GET 回长度或 `-ENODATA`）。
6. `FSETXATTR`/`FGETXATTR` fixed 已注册槽路径：把真实文件 fd 注册进固定文件表后，用 `IOSQE_FIXED_FILE` +
   `fd=槽号` 设/读成功；未注册槽号（含越界）`-EBADF`。
7. 非文件对象：memfd/pipe 句柄走 `FGETXATTR`/`FSETXATTR`（普通 fd）→ `-EOPNOTSUPP`（本层 T4 口径）。
8. path 版忽略 `fd`：`GETXATTR`/`SETXATTR` 传 `fd=999` 仍成功。
9. `lx_uring_op_supported`：`REGISTER_PROBE` 对 op 41/42/43/44 标 1；既有 20 位
   （0/1/2/3/4/5/17/18/19/21/22/23/24/25/28/35/36/37/38/39）仍为 1；仍不支持位（6/11/20 等）为 0；
   `T55 H` 段循环订正为 24 位 `keep` 集合并断言 op41–44 = 1。
10. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
    `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
11. 不得把 `SETXATTR`/`GETXATTR` 的 path 错读成 `addr`（name）或 `len`，也不得把 name 错读成 `addr3`：
    必须用 `addr=name`、`addr2=value/buf`、`addr3=path` 差分（把 path 放 addr、name 放 addr3 必红）。
12. 必须真读 `flags@28` 并按其 errno 分叉：GET 非 0 必须 `-EINVAL` 且先于 name/path/fd；
    SET 未知位必须 `-EINVAL` 且先于 name；`CREATE`/`REPLACE` 必须走 T4 语义（`-EEXIST`/`-ENODATA`），
    不得静默当 0 覆盖。
13. path 版必须真判 `IOSQE_FIXED_FILE → -EBADF` 且先于 flags/name（`fixed+badflag` 必须 `-EBADF`）；
    fd 版必须真按 prep 顺序（flags/name/size 先于 fd 解析），`badfd+badflag` 必须是 `-EINVAL`、
    `badfd+nullname` 必须是 `-EFAULT`，不得反过来先把 fd 解析成 `-EBADF`。
14. 不得把 `buf_index` 当 T54/T55 一样拒成 `-EINVAL`（WSL 四者皆忽略，`buf_index=1` 必须成功）；
    也不得对 `file_index` 或 path 版 `fd` 做校验。
15. 不得为了「成功」伪造文件系统对象或绕过属性表：值必须真正写进属性表并能被 syscall `getxattr` 或后续
    `GETXATTR` 读回；不得把未实现的 opcode 标进 `lx_uring_op_supported`；不得改号表/碰 17 个 WIP 文件。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：T56 实现（4 opcode + name 拷贝/路径与 fd 解析 helper + op_supported）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t56` 用例、main 接线、`T55 H` probe 循环订正。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。
