# T87：AF_UNIX 命名 socket 落 VFS 节点 + Shell 功能可裁切与 history -c（选型与判据，起批前冻结）

日期：2026-12-19　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「有冲突就改 vfs…shell 也要支持更多东西…可裁切…一次性把能做的做完」：① 本地 `ark_vfs` 仓新增「命名 socket 节点」——POSIX AF_UNIX pathname socket 在没有真实磁盘文件系统的环境下也能在 VFS 命名空间里占位（`bind` 建节点、`unlink` 删节点、`stat`/`readdir` 报 `S_IFSOCK`、`open` 报 `-ENXIO`），Linux ABI 层 `AF_UNIX` 的 pathname `bind` 升级为真正落 VFS socket 节点，`unlinkat`/解绑/umount 同步清理；② Ark RTOS 主仓 Shell 与独立 `arkshell` 仓把历史命令、Ctrl+R 历史搜索、Tab 补全、ANSI 颜色做成 Kconfig + `-D` 可裁切开关（关闭即从结构体/命令表/代码里真正编掉），`history` 命令支持 `history -c` 清空。

## 1. 选型

### 1.1 逐条选型依据

- **命名 socket 节点放在 `ark_vfs` 核心而不是某个文件系统**：socket 节点是一个叶子对象，不属于普通文件/目录数据，若要求每种文件系统都支持特殊文件类型，ramfs/lfs/devfs/procfs 都要长一遍。改为核心自带一张小表 `ARK_VFS_MAX_SOCKS=8`，与挂载点路径关联，`ark_vfs_sock_bind/release/exists` 作为公共 API；`stat`/`readdir` 报 `ARK_S_IFSOCK(0xC000)`，`open` 报 `ARK_E_NXIO(-16)`，`mkdir`/`rmdir`/`rename`/`chmod`/`chown`/`utimes`/`unlink`/`umount` 全部接线（chmod/chown/utimes 改的是节点元数据，类型位保持 `S_IFSOCK`；umount 会清掉属于该挂载点的节点并回收槽位）。新配置宏 `ARK_VFS_ENABLE_SOCK_NODES`（默认 1，可裁切；关闭后公共入口返回 `ARK_E_NOSYS`，表与所有 socket 节点路径编掉）与 `ARK_VFS_MAX_SOCKS`（默认 8）。
- **门面薄封装**：`arkrtos_vfs.h` 增 `ARKRTOS_VFS_S_IFSOCK`、`arkrtos_vfs_app_sock_bind(path)`、`arkrtos_vfs_app_sock_release(path)`；`arkrtos_vfs.c` 在 enabled/disabled 两分支分别转调 `ark_vfs_sock_bind/release` 与 `ARKRTOS_VFS_ENOSYS`，参数空/空串返回 `ARK_E_INVAL`。
- **AF_UNIX bind/store 口径**：pathname `bind`（非抽象名）在解析成绝对路径后先检查长度（含 NUL 不超过 `LX_PATH_MAX=64`；超限 `-ENAMETOOLONG`），再调 `arkrtos_vfs_app_sock_bind()`；返回 `ARK_E_EXIST` → `-EADDRINUSE`，其余经 `lx_vfs_to_errno` 映射（父不存在 `-ENOENT`、父非目录 `-ENOTDIR`、只读 `-EROFS`、表满 `-ENOSPC`、裁切 `-ENOSYS`）。成功后把归一化绝对路径记进 `lx_unx_t.abs_path[LX_PATH_MAX]`（供相对路径绑定后 `unlinkat("/dir/rel")` 摘名时二次匹配，并供解绑释放 VFS 节点）。抽象名（`sun_path[0]==0`）不落 VFS，跳过节点创建。
- **摘名清理**：`lx_unx_unbind_path` 命中后（按原名或按归一化 `abs_path` 匹配）调用 `arkrtos_vfs_app_sock_release(abs_path)` 删除 VFS 节点，避免 unlink 后节点残留导致重 bind 误报 `-EADDRINUSE`。`lx_dt_of` 增加 `S_IFSOCK → LX_DT_SOCK(12)`，`lx_vfs_to_errno` 增加 `LX_VFS_ENXIO → -ENXIO`。
- **Shell 裁切（主仓 + 独立 arkshell 仓一致）**：四个开关 `ARK_SHELL_ENABLE_HISTORY`、`ARK_SHELL_ENABLE_AUTOCOMPLETE`、`ARK_SHELL_ENABLE_HISTORY_SEARCH`、`ARK_SHELL_ENABLE_COLOR` 都用 `#ifndef` 保护，允许工程文件 `-D` 直接覆盖；主仓 `ark_shell_config.h` 另回退读取 Kconfig 生成的 `ARKRTOS_SHELL_HISTORY` / `AUTOCOMPLETE` / `HISTORY_SEARCH` / `COLOR`（默认全部 `=y`），并强制 `HISTORY=0` 时 `HISTORY_SEARCH=0`。关闭历史即去掉环形缓冲结构、上下箭头/Ctrl+P/N 翻阅与 `history` 命令；关闭历史搜索去掉 Ctrl+R（及搜索状态字段）；关闭 Tab 补全去掉补全探测；关闭颜色把颜色宏变空串。`Kconfig.features` 在 `ARKRTOS_USE_SHELL` 菜单下新增四个 `=y` 项，`config/arkrtos_defconfig` 同步，`genconfig.py` 重新生成 `arkrtos_autoconf.h`（含四个新宏）。
- **`history -c`**：`cmd_history` 支持 `history [-c]`（无参数打印带编号历史；`-c` 清空 `count/current_index/saved_line` 并返回 0；非法参数打印 usage 返回 -1），命令注册表 max_args 从 1 改为 2，help 文案改为 `Show the command history: history [-c]`；独立 arkshell 命令层同样注册 `history [-c]`，并新增 `ark_shell_commands_bind_shell()` 绑定 Shell 实例。
- **文档**：主仓 `docs/内核Shell控制台使用说明.md/.en.md` 新增 §2.2 裁切开关表与 §3.2 交互按键、§6 边界补充；`docs/已知限制.md/.en.md` 增加 T87 行；`docs/VFS路径命名空间.md/.en.md` 补 socket 节点说明；路线图增加 T87 批行与统一读数；本判据文档 + 两个 README 索引。独立 `arkshell` 更新 `README.md`/`USER_MANUAL.md`/`main.c` 注释（`history [-c]`、`HISTORY_SEARCH` 默认 1、`-D` 覆盖与 Kconfig 映射）。

### 1.2 诚实边界

1. **pathname 长度受 `LX_PATH_MAX=64` 约束**：AF_UNIX bind 落 VFS 节点后，归一化后的绝对路径（含 NUL）必须 ≤ 64 字节，即 absolute pathname 最多 63 字符；超过时 bind 如实返回 `-ENAMETOOLONG`（T84 时 107 字节 pathname 曾可用，T87 起受 VFS 路径上限约束；107 字节抽象名不受影响，仍走内存名字表）。未提高 `ARK_VFS_PATH_MAX`（嵌入式 RAM 成本）。
2. **抽象名不落 VFS**：`sun_path[0]==0` 的抽象名只存在于 `s_unx` 内存名字表，不创建 VFS 节点，`ls`/`stat` 不可见，`unlinkat` 按原名摘除（抽象名本身不可 unlink）。
3. **socket 节点只是占位，不承载数据**：`open()` 返回 `-ENXIO`；`read`/`write` 自然走不到（无 fd）；连接数据通路仍是 T84 的 `s_unx` + `s_sp` SOCKPAIR 机制。
4. **socket 表容量上限**：`ARK_VFS_MAX_SOCKS=8`，满时 bind 经 `ARK_E_FULL` 映射为 `-ENOSPC`；裁掉 `ARK_VFS_ENABLE_SOCK_NODES` 时公共入口返回 `ARK_E_NOSYS`，AF_UNIX pathname bind 返回 `-ENOSYS`。
5. **节点表的挂载点归属**：umount 清掉属于该挂载点的节点并回收槽位；跨挂载点的同名路径不会混淆（节点表存归一化绝对路径 + 匹配规则由 ark_vfs 实现）。
6. **宿主桩限制**：`test_linux_abi_host.c` 的 socket 节点桩 `STUB_SOCK_MAX=16`、`g_sock_paths[16][64]` 按 64 字节截断；与真实 `ark_vfs` 同口径（EXIST→-7、父不存在→-1、父非目录→-6、满→-3），但它是记录型桩，节点真实语义（stat/readdir/open/umount 集成）由 `test_vfs_host.c` 对真 `ark_vfs` 核心验证。
7. **Shell 裁切的边界**：裁切只覆盖历史、历史搜索、Tab 补全、颜色四个开关；行编辑核心、快捷键（Ctrl+A/E/B/F/C/D/L/U/K/W 等）与 `history` 命令本体不裁；关闭历史时 `cmd_history` 整个编掉，主仓历史缓冲 `ark_shell_t.history` 随之消失（省约 1 KB 级结构体）。主仓与独立 `arkshell` 是两套代码，行为一致但独立维护。
8. **独立 `arkshell` 仓的 Kconfig 映射**：该仓自身没有 Kconfig，只做 `#ifndef` + `-D` 覆盖；Kconfig 名称映射由集成方（Ark RTOS 主仓）完成。

## 2. 判据（正向 + 反假绿）

1. **ark_vfs socket 节点核心（`test_vfs_host.c::test_socket_nodes`）**：bind 参数错误 `NULL`/空串 `ARK_E_INVAL`；父目录不存在 `ARK_E_NOENT`；父非目录 `ARK_E_NOTDIR`；目标已被文件或目录占用 `ARK_E_EXIST`；正常 bind 成功且重复 bind `ARK_E_EXIST`；`stat_meta` 类型 `S_IFSOCK`、权限 0777、size 0；`open`（含 `O_DIRECTORY`）返回 `ARK_E_NXIO`；`readdir` 列出节点并带 `S_IFSOCK`；`mkdir` `ARK_E_EXIST`、`rmdir` `ARK_E_NOTDIR`、`rename` 覆盖已存在目标 `ARK_E_EXIST` / 改名成功；`chmod`/`chown`/`utimes` 改元数据且类型位不变；`unlink` 删除节点、`sock_release` 重复释放 `ARK_E_NOENT`；umount 清节点并回收槽位（重新 mount 后可再次绑定）。
2. **AF_UNIX pathname bind 落 VFS 节点（`test_linux_abi_host.c` T84/T86 用例）**：bind 成功调用 `arkrtos_vfs_app_sock_bind` 且传入归一化绝对路径（含相对名 cwd 归一为 `/dir/rel`）；VFS 节点已存在 → `-EADDRINUSE`；相对路径 unlink 释放对应节点；63 字符路径 bind 成功、getsockname 长度 65（alen 含 NUL 口径按既有断言）；107 字节相对 pathname bind 返回 `-ENAMETOOLONG`、getsockname 总长 2（未绑定）。
3. **syscall 面**：`getdents64` 对 socket 节点报 `LX_DT_SOCK(12)`；`open` 命中 socket 节点返回 `-ENXIO`（`LX_VFS_ENXIO` 映射）；`unlinkat` 摘名释放 VFS 节点后可重新 bind。
4. **Shell 裁切（主仓）**：默认配置 4 开关全开，`history` 打印历史、`history -c` 清空、`history -x` 非法参数打印 usage 返回 -1 且不改 count；`-DARKRTOS_SHELL_HISTORY=0` 或 Kconfig `ARKRTOS_SHELL_HISTORY=n` 时 `test_shell_core_host`/`test_shell_misc_host` 相关用例编译掉且 0 告警编译通过；`HISTORY_SEARCH=0`/`AUTOCOMPLETE=0`/`COLOR=0` 同样可编译通过；`config/arkrtos_defconfig` 与 `arkrtos_autoconf.h` 含 4 个新宏。
5. **Shell 裁切（独立 `arkshell` 仓）**：默认 / HISTORY=0 / HISTORY=0+SEARCH=1 / AUTOCOMPLETE=0+COLOR=0 / 全关 五组 `-std=c99 -Wall -Wextra -Werror` 编译通过；`history -c`/非法参数行为与主仓一致；默认 `HISTORY_SEARCH=1`。
6. **反假绿**：VFS 用例断言节点表中的真实元数据（type/size/uid/gid/mtime）与删除后的 `NOENT`，而不是只看返回码；Linux ABI 用例断言 `g_sock_last` 收到的绝对路径与 `g_sock_bind_calls`/`g_sock_release_calls` 计数；Shell 用例断言 `-c` 后 `history.count==0` 且后续 `history` 无输出；裁切档必须真实编译（不是预处理跳过断言）。
7. **不造假与最小改动 / 构建门禁 / 文档**：主仓改动限于 `ark_vfs` 组件 sync、`arkrtos_vfs.h/.c`、`arkrtos_linux_abi.c`、shell 四开关与 `history -c`、对应宿主测试、Kconfig/defconfig/autoconf 与双语文档；本地 `ark_vfs` 仓独立提交并推送 `origin master`；独立 `arkshell` 仓改动提交推送；不碰 17 个用户 WIP 与未跟踪 `"\357\200\201"`；门禁统一多核重跑（linux_abi/warn/icount_stack/coverage `--jobs 8`/format/全量 `ci_gate.py --jobs 8 --timeout 2400`），基线 97.60 不变、禁 `--update`；逐文件 `git add`，主仓与 `arkshell` 提交推送 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引。
- 本地 `ark_vfs` 仓（`D:\工作\git_project\ark_vfs`，commit `197a108` 已推 `origin master`）：`ark_vfs.h`/`ark_vfs_config.h`/`ark_vfs_core.c`/`ark_vfs_ramfs.c`/devfs/procfs 接入 socket 节点表，新增 `ark_vfs_sock_bind/release/exists`、`ARK_E_NXIO`、`ARK_S_IFSOCK`、`ARK_VFS_ENABLE_SOCK_NODES`、`ARK_VFS_MAX_SOCKS`，tests 318 checks（no-sock 253 checks）通过。
- 主仓 `kernelsrc/components/ark_vfs/*`（sync 上述改动）、`kernelsrc/include/arkrtos_vfs.h`、`kernelsrc/src/arkrtos_vfs.c`：门面接口。
- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_unx_t.abs_path`、`lx_unx_vfs_bind_chk` 落 VFS 节点与长度检查、`lx_unx_bind` 记录绝对路径、`lx_unx_unbind_path` 释放节点、`lx_dt_of`/`lx_vfs_to_errno` 扩展。
- `kernelsrc/tests/test_linux_abi_host.c`：socket 节点桩（`STUB_SOCK_MAX=16`）与 T84/T86/T87 断言更新；`kernelsrc/tests/test_vfs_host.c`：`test_socket_nodes()`。
- Shell：`kernelsrc/shell/ark_shell/{ark_shell_config.h,ark_shell.h,ark_shell.c,ark_shell_history.h,ark_shell_history.c}`、`kernelsrc/shell/{arkrtos_shell.c,arkrtos_shell_fs.c,arkrtos_shell_internal.h,arkrtos_shell_misc.c}`、`kernelsrc/tests/{test_shell_misc_host.c,test_shell_core_host.c}`、`config/kconfig/Kconfig.features`、`config/arkrtos_defconfig`、`kernelsrc/include/arkrtos_autoconf.h`。
- 独立 `arkshell` 仓：`src/ark_shell_config.h`、`src/ark_shell.h`、`src/ark_shell_history.h/.c`、`src/ark_shell.c`、`src/ark_shell_commands.h/.c`、`README.md`、`USER_MANUAL.md`、`main.c`。
- 文档：`docs/内核Shell控制台使用说明.md/.en.md`、`docs/已知限制.md/.en.md`、`docs/VFS路径命名空间.md/.en.md`、`docs/Linux二进制100%兼容-口径与路线图.md`、本判据文档、两个 README 索引；§4 记录实现附记、门禁读数与未覆盖行核对。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现与测试落地

- 生产（`kernelsrc/src/arkrtos_linux_abi.c`）：
  - `lx_unx_t` 增加 `char abs_path[LX_PATH_MAX]`（约 1959 行），`lx_unx_slot_init` 清零。
  - `lx_unx_vfs_bind_chk`（约 12180–12230 行）：解析成绝对路径后检查长度（`k+1 > LX_PATH_MAX` → `-LX_ENAMETOOLONG`），调用 `arkrtos_vfs_app_sock_bind(full)`；`LX_VFS_EEXIST → -LX_EADDRINUSE`，其余 `lx_vfs_to_errno(rc)`；成功时回填 `full_out`。
  - `lx_unx_bind`（约 12237–12330 行，两个路径分支）：调用 `lx_unx_vfs_bind_chk(..., full, sizeof(full))`；非抽象名把 `full` 拷入 `s_unx[u].abs_path`。原实现的二次容量检查（`(k + 1u) > LX_PATH_MAX` 回滚）因 `lx_unx_vfs_bind_chk` 已保证绝对路径长度不超过 `LX_PATH_MAX`、且 `sizeof(abs_path) == LX_PATH_MAX` 而结构性不可达，已删除（消除 2 处死分支）。
  - `lx_unx_unbind_path`（约 7100–7140 行）：先按原名匹配，再按 `abs_path` 匹配（覆盖相对路径 bind 后用绝对路径 unlink 的情形）；命中且非抽象名时调用 `arkrtos_vfs_app_sock_release(s_unx[u].abs_path)`。
  - `LX_DT_SOCK(12)`（`lx_dt_of` 支持 `ARKRTOS_VFS_S_IFSOCK`）与 `LX_VFS_ENXIO(-16)` 映射。
  - **`S_IFSOCK` 与 `S_IFDIR` 位重叠修复**：`ARKRTOS_VFS_S_IFSOCK=0xC000` 含 `S_IFDIR` 的 `0x4000` 位，凡用 `(mode & S_IFDIR)` 判断目录的位置都会把 socket 节点误判为目录。`kernelsrc/src/arkrtos_linux_abi.c` 所有目录类型判断改为 `(mode & ARKRTOS_VFS_S_IFMT) == ARKRTOS_VFS_S_IFDIR`（`lx_stat_fill` nlink、`rename` 目录通知判定 ×2、`chdir`/挂载点目录校验 ×2、inotify `ONLYDIR`/`isdir` 字段、fanotify `isdir`），`lx_open_core` 在目录判断之前增加 `IFMT == IFSOCK → -LX_ENXIO`（Linux 同义：socket 节点不可 open）。
  - `kernelsrc/shell/arkrtos_shell_fs.c` 同步修复三处 `(mode & S_IFDIR)` 位判断为 `IFMT` 相等判断（`ls -l` 文件参数、`<dir>` 标注、`stat` 的 `is_dir` 输出），socket 在 `stat`/`ls -l` 下正确显示为 `socket`/`srwxrwxrwx`。
- 生产（`kernelsrc/include/arkrtos_vfs.h`、`kernelsrc/src/arkrtos_vfs.c`）：`ARKRTOS_VFS_S_IFSOCK`、`arkrtos_vfs_app_sock_bind/release`（enabled 转调 `ark_vfs_sock_bind/release`，disabled 返回 `ARKRTOS_VFS_ENOSYS`；空参 `ARK_E_INVAL`）。
- 组件 sync（`kernelsrc/components/ark_vfs/*`）：与本地 `ark_vfs` 仓 `197a108` 同步（socket 节点表、`ARK_E_NXIO`、`ARK_S_IFSOCK`、`ARK_VFS_ENABLE_SOCK_NODES`、`ARK_VFS_MAX_SOCKS=8`、core/ramfs/devfs/procfs 集成）。
- Shell（主仓）：`ark_shell_config.h` 四开关 `#ifndef` + Kconfig 回退（`ARKRTOS_SHELL_HISTORY` 等，默认全开，`HISTORY=0` 强制 `HISTORY_SEARCH=0`）；`ark_shell.h/.c`、`ark_shell_history.h/.c` 条件编译；`arkrtos_shell_misc.c` 的 `cmd_history` 包 `#if ARK_SHELL_ENABLE_HISTORY` 并新增 `-c`/非法参数；`arkrtos_shell.c` 注册与 help 改 `history [-c]`、max_args 2；`arkrtos_shell_fs.c` 的 `vfs_stat`/`perm_string` 支持 `IFSOCK` 报 `socket`；`Kconfig.features` 新增四个 `depends on ARKRTOS_USE_SHELL` 项；`config/arkrtos_defconfig` 四个 `=y`；`arkrtos_autoconf.h` 重新生成。
- 测试：`test_vfs_host.c::test_socket_nodes()`（真 `ark_vfs` 核心：bind/父目录错误/冲突/stat/readdir/open NXIO/mkdir/rmdir/rename/chmod/chown/utimes/unlink/release/umount 清节点，覆盖 §2 判据 1）；`test_linux_abi_host.c` 新增 `STUB_SOCK_MAX=16` 节点桩与 T84/T86/T87 断言（pathname bind 传绝对路径、63 字符成功、107 字节 `-ENAMETOOLONG`、unlink 释放节点）；`test_shell_misc_host.c` 新增 `history -c`/`-x`/失败不改 count 断言，`test_shell_core_host.c` 更新 history 期望行为 `history [-c]` max_args 2；`test_linux_abi_host.c` 新增 `t87_sock_node()`（对 `S_IFSOCK` 节点 `open`/`O_RDWR open` 均回 `-ENXIO`、`getdents64` 条目 `d_type=DT_SOCK(12)`）；`test_shell_fs_host.c` 新增 socket 节点 `stat`（`Type: socket`、`Mode: srwxrwxrwx`）与 `ls -l`（`srwxrwxrwx`）断言。裁切验证：`compile_variant.py shellcore/shellmisc -DARKRTOS_SHELL_HISTORY=0` 与五组 `-D` 组合编译通过。

### 4.2 门禁与覆盖率

- `linux_abi_gate.py`：14 passed / 0 failed（LINUX-ABI-GATE OK）。
- `warn_gate.py`：322 个宿主可编 TU 零告警（WARN-GATE OK；`arkrtos_linux_abi.c` 的 `-Wshadow` 由 `lx_unx_unbind_path` 内层 `k` 改复用外层变量消除）。
- `icount_stack_gate.py`：10 passed / 0 failed（ICOUNT-STACK-GATE OK）。
- `format_gate.py`：OK（739 个自有 C/asm 文件干净）。
- `coverage_gate.py --jobs 8`：OK（83 个模块均不低于基线；`arkrtos_linux_abi` 97.88%、`arkrtos_vfs` 98.89%；基线 97.60 不变、未 `--update`、未改 `tools/coverage_gate.py`）。
- 13 档并集（`collect_t78_cov.py` + `analyze_t78_cov.py`）：**97.8693%**（21864/22340，未覆盖 **476** 行，源文件 52410 行；linuxabiarm/linuxabiarmfilemap 仅 10% 仍按既有口径入并集）。本批新增/修改的可执行行在并集中全部命中：`lx_open_core` 的 `IFSOCK → -LX_ENXIO`、`lx_dt_of` 的 `LX_DT_SOCK`、`lx_vfs_to_errno` 的 `LX_VFS_ENXIO`、`lx_unx_vfs_bind_chk`/`lx_unx_bind`/`lx_unx_unbind_path` 的 T87 分支均不在 `cov_t78_uncovered.txt` 中。

- 全量 `ci_gate.py --jobs 8 --timeout 2400`：**142 passed / 1 failed / 0 skipped**（local profile）。唯一失败项为既有预期的 `api-doc`（17 个用户 WIP 导致 `docs/api/Ark RTOS API参考.md` stale，不提交用户 WIP，故不重新生成）；其余 142 项全过，含 `linux-abi-host`、`warn-clean`、`coverage-host`、`icount-stack`、`doc-index`、`format`、`shell-auth`、`smp-sym`、`config-generated`。
- 过程记录：首次全量并行跑出 3 项红：`api-doc`（既有预期）；`shell-auth` 的 A-Kconfig 防假绿自检（新增四个 Shell 开关插在 `ARKRTOS_USE_SHELL_AUTH` 之前，自检按首个 `depends on ARKRTOS_USE_SHELL` 做变异时改错了块）；`smp-sym`（8 路并发下 QEMU 节拍超时假红）。修正：把四个开关整体移到 `ARKRTOS_USE_SHELL_AUTH`/`ARKRTOS_SHELL_AUTH_TRIES` 之后并重新生成 `arkrtos_autoconf.h`（语义不变、`config-generated` 仍绿）；`shell-auth` 单独复跑通过、`smp-sym` 单独复跑通过；随后全量复跑得上述 142 passed / 1 failed。

### 4.3 本批新增未覆盖行清单与结构性证据

- 本批在 `kernelsrc/src/arkrtos_linux_abi.c` 的 T87 新增可执行行 **0 行未覆盖**（逐行核对 `cov_t78_uncovered.txt`：与 T87 相关的新增/修改区段无条目；`lx_open_core` 的 `IFSOCK → -LX_ENXIO`、`lx_dt_of` 的 `LX_DT_SOCK(12)`、`lx_vfs_to_errno` 的 `LX_VFS_ENXIO` 分别由 `t87_sock_node` 与既有 `linuxabisocket`/`linuxabi64sock` 档覆盖）。
- 13 档并集剩余 **476** 行未覆盖，全部为既有 T82–T86 清单随行号平移（T82 判据 §4.3 的 446 行 + T83 §4.3 的 10 行 + T84 §4.3 的 16 行 + T86 §4.3 的 3 行结构性不可达 + 1 行既有守卫随行号平移），逐行证据见对应判据文档；本批未新增结构性不可达行。
- 本批删除了 2 处（共 4 个物理行）结构性不可达的冗余检查：`lx_unx_bind` 把 `full` 拷入 `s_unx[u].abs_path` 前的 `(k + 1u) > LX_PATH_MAX` 回滚分支。证据：`lx_unx_vfs_bind_chk` 已先做 `(k + 1u) > LX_PATH_MAX → -LX_ENAMETOOLONG` 并返回成功，调用方拿到的 `full` 长度必 ≤ `LX_PATH_MAX - 1`，而目标缓冲区 `abs_path[LX_PATH_MAX]` 大小相同，该分支在任何输入下都不可达；删除后不改变对外语义（107 字节路径仍由前序检查回 `-ENAMETOOLONG`，63 字符路径仍成功）。

### 4.4 与 WSL 差异/订正

- **T86 判据 §1.2 边界 4 的升级**：T86 写明「AF_UNIX 不创建 VFS socket inode」，T87 起 pathname bind 真正在 `ark_vfs` 建 socket 节点，`stat`/`ls` 可见（`S_IFSOCK`）、`open` 报 `-ENXIO`、`unlinkat`/解绑/umount 清理；抽象名仍不落 VFS。原 T86 文档本文不改，以本批为准。
- **pathname 上限变化**：T84 曾允许 107 字节 pathname 只存在内存名字表；T87 落 VFS 节点后受 `LX_PATH_MAX=64`（含 NUL）约束，absolute pathname 最长 63 字符，超限 `-ENAMETOOLONG`；抽象名 107 字节上限不变。
- **socket 节点表容量**：`ARK_VFS_MAX_SOCKS=8`，满时 `-ENOSPC`；可裁切 `ARK_VFS_ENABLE_SOCK_NODES=0`（入口 `ARK_E_NOSYS`，AF_UNIX bind 失败 `-ENOSYS`）。
- **Shell 裁切**：Kconfig 符号属于主仓；独立 `arkshell` 仓无 Kconfig，只提供 `-D` 覆盖。
