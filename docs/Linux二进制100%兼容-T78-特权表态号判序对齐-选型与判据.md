# T78：§3.2 剩余 -ENOSYS/-EPERM 表态号判序对齐：mount(40)/umount2(39)/chroot(51)（选型与判据，起批前冻结）

日期：2026-12-18　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

路线图 §3.2 里还剩 24 行「回 -ENOSYS / -EPERM」的表态号（`s_lx_unsup[]` 表）。本批逐条按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t78_probe.c`..`t78_probe5.c` 实测与 Linux 6.12/7.3 源码复核后，把 **mount(40)/umount2(39)/chroot(51)** 三个从「一律 -EPERM」做成**能力门之前的真实判序**（字符串/数据拷贝 → 路径解析与存在性 → flags/目录/权限校验，先回 -EFAULT/-ENOENT/-ENOTDIR/-EACCES/-EINVAL，全部通过才 -EPERM）；其余 **21 行** 逐条给出保持原表态的源码/实测依据（Linux 第一判即能力门、`sys_ni_syscall`、或档位性缺失），不改、不假实现。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（x86_64 内核 6.18.58.1-microsoft-standard-WSL2，用户 `xw`；`t78_probe.c`..`t78_probe5.c`，`errno` 数值如实记录）：

| 用例 | WSL 6.18 实测 | 本层现状（T77） | 本批判定 |
|------|---------------|------------------|---------|
| mount 字符串/数据指针 | `mount(NULL,NULL,NULL,0,NULL)` → 14(EFAULT)；`mount("none",NULL,...)` → 14；`mount("none",(char*)1,...)` → 14；`mount((char*)1,"/tmp","x",0,NULL)` → 14；`mount("none","/tmp",(char*)1,0,NULL)` → 14；`mount("none","/tmp","x",0,(void*)1)` → 14；dev 5000 字符（无 NUL）→ 22(EINVAL) | `{40u,-LX_EPERM}` | **同：源码 `SYSCALL_DEFINE5(mount)` 先 `copy_mount_string(type)` → `copy_mount_string(dev)` → `copy_mount_options(data)` → `do_mount`；NULL 允许；坏指针 `-EFAULT`；type/dev 超过 cap（`strndup_user` 按 PATH_MAX）无 NUL → `-EINVAL`（层内 cap 用 `LX_PATH_MAX=64`，边界 2）；data 非 NULL 只验证首字节可读（Linux 整页首字节不可读才 EFAULT，边界 3）** |
| mount 路径与 flags 判序 | 不存在路径 → 2(ENOENT)；不存在路径 + `0x80000000` → 2；`/etc/passwd`（普通文件）→ 1(EPERM)；`/tmp` + `0x80000000` → 22(EINVAL)；`/tmp` + `0xc0ed0000`/`0xc0ed0001`/`0x0000c0ed` → 1(EPERM)；`/tmp` + `0x100000000`/`0x8000000000000000`/`0xdeadbeef00000000` → 22(EINVAL)；data 跨页边界可读 → 1(EPERM) | `{40u,-LX_EPERM}` | **同：路径存在性（`stat_meta` 失败 `-ENOENT`，不要求目录）先于 flags；flags 先按 `path_mount` 剥 MS_MGC 魔法（`(flags & 0xffff0000)==0xc0ed0000` 清高 16 位），再 `MS_NOUSER(0x80000000)` → `-EINVAL`；WSL 的 >32 位 flags → `-EINVAL` 按 WSL 读数实现 `flags >> 32 != 0 → -EINVAL`（上游 6.12/7.3 源码未见该高位检查，差异来源未查明，边界 5）；全部通过后 `-EPERM`** |
| umount2(39) | `umount2("/tmp",0xdeadbeef)` → 22(EINVAL)；`umount2("/no_such_dir_xyz",0xdeadbeef)` → 22（flags 先）；`umount2(NULL,0)` → 14(EFAULT)；`umount2("",0)` → 2(ENOENT)；`umount2("/no_such_dir_xyz",0)` → 2；`umount2("/tmp",0)` → 1(EPERM) | 已有 flags 白名单 → `-EINVAL`，其余 `-EPERM` | **同：`ksys_umount` 第一行 flags 白名单 `MNT_FORCE(1)/MNT_DETACH(2)/MNT_EXPIRE(4)/UMOUNT_NOFOLLOW(8)`（int 形参，按 32 位判）越界 `-EINVAL`；随后路径拷贝（`-EFAULT`/`-ENAMETOOLONG`）→ 解析存在性（`-ENOENT`）→ `-EPERM`** |
| chroot(51) | `chroot(NULL)` → 14；`chroot((char*)1)` → 14；`chroot("")` → 2；`chroot("etc")` → 2；`chroot("/no_such_dir_xyz")` → 2；`chroot("/etc/passwd")` → 20(ENOTDIR)；mode 0666 目录 → 13(EACCES)；`chroot("/tmp")`/`chroot(".")` → 1(EPERM) | `{51u,-LX_EPERM}` | **同：Linux `SYSCALL_DEFINE1(chroot)` 先 `user_path_at(LOOKUP_FOLLOW|LOOKUP_DIRECTORY)`（EFAULT/ENOENT/ENOTDIR）→ `path_permission(MAY_EXEC/MAY_CHDIR)`（目录无可执行位 → `-EACCES`，按本层 `lx_access_core` 的 root 语义 `(mode & 0x49)==0` 判）→ `!ns_capable(CAP_SYS_CHROOT)` → `-EPERM`；不做 chroot 切换** |
| pivot_root/vhangup/acct/init_module/delete_module/reboot/swapoff/finit_module/kexec_file_load | `pivot_root(NULL,NULL)`/`("/","/tmp")` → 1；`vhangup()` → 1；`acct(NULL)/(char*)1/path` → 1；`init_module(0,0,"")`/坏指针 → 1；`delete_module(NULL,0)`/`"nope"` → 1；`finit_module(-1/9999,"",0)` → 1；`reboot(0x1234,...)`/合法 magic → 1；`swapoff(NULL)`/`"/tmp"` → 1；`kexec_file_load(-1,-1,0,0,"")` → 1 | 对应表行 `-LX_EPERM` | **不改：Linux 首判即 capability 门（reboot 源码第一条 `ns_capable(CAP_SYS_BOOT)`；kexec_file_load 首判权限），WSL 实测亦为 EPERM，保持 `-EPERM`** |
| kexec_load(104) | WSL 一律 38(ENOSYS)（WSL 内核未开 CONFIG_KEXEC） | `{104u,-LX_EPERM}` | **保持 `-EPERM`：Linux 6.12 `kernel_kexec.c` `kexec_load_check()` 第一条 `!kexec_load_permitted(image_type)` → `-EPERM`（判在 flags/nr_segments 校验之前）；WSL 的 ENOSYS 是内核配置关闭导致，差异如实记录（边界 9）** |
| swapon(224) | `swapon(NULL,0)`/`("/tmp",0)` → 1 | 已有 flags 白名单 → `-EINVAL`，其余 `-EPERM` | **不改：`SYSCALL_DEFINE2(swapon)` 先 flags 白名单 `-EINVAL` 再权限 `-EPERM`（既有 precheck 保留）** |
| nfsservctl(42)/arch_specific_syscall(244) | `nfsservctl(0,0,0)` → 38(ENOSYS)（244 在 x86_64 非 arch_specific 号，不适用） | `{42u,-LX_ENOSYS}`、`{244u,-LX_ENOSYS}` | **不改：Linux 两者均为 `sys_ni_syscall` → `-ENOSYS`，本层同义** |
| pkey_mprotect(288)/pkey_alloc(289)/pkey_free(290) | WSL x86 有 pkeys：`pkey_alloc(0,0)` → 28(ENOSPC)、`pkey_alloc(1,0)`/`(0,0x1000)` → 22(EINVAL)、`pkey_free(任意)` → 22、`pkey_mprotect(NULL,0,0,0)` → 0 | 三行 `-LX_ENOSYS` | **不改：Linux 6.12 `mm/mprotect.c` 三个 `SYSCALL_DEFINE` 全在 `#ifdef CONFIG_ARCH_HAS_PKEYS` 内；LoongArch `arch/loongarch/Kconfig` 无 `ARCH_HAS_PKEYS`，这三个号落回 `sys_ni_syscall` → `-ENOSYS` 与 Linux 同义；WSL x86 读数只作记录不照抄** |
| shmget/shmctl/shmat/shmdt(194–197) | — | 非 `PAGING_SHM` 档 `-LX_ENOSYS` | **不改：档位性缺失；`ARKRTOS_USE_PAGING_SHM==1` 档 T21/T22 已是受限真实现** |
| ptrace(117) | — | 非 `FORK` 档 `-LX_ENOSYS` | **不改：档位性缺失；`ARKRTOS_USE_LINUX_FORK==1` 档 T77 已是控制面受限真实现** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只把 `mount(40)`/`umount2(39)`/`chroot(51)` 的**判序**对齐到 Linux 能力门之前；**不造挂载/卸载/chroot 效果**（最终仍一律 `-EPERM`，不返回 0），不写任何状态；其余 21 行表态号不改（逐条依据见 §1.1）。
2. 路径字符串仍受本层 `LX_PATH_MAX=64` 限制（Linux PATH_MAX=4096）：路径超长 `-ENAMETOOLONG`；mount 的 `type`/`dev` 字符串复用同一 cap，超长按 Linux `strndup_user` 返回 `-EINVAL`（WSL 5000 字符 dev 实测 EINVAL）。
3. mount 的 `data` 参数：NULL 允许；非 NULL 只验证首字节可读（`copy_from_user` 1 字节），不可读 `-EFAULT`。Linux `copy_mount_options` 拷一整页且只有整页第一个字节不可读才 `-EFAULT`、部分可读照常继续；本层不解析挂载选项内容，该差异只影响「首字节可读但后续不可读」的边角（本层继续走后续判序，Linux 也给 EPERM）。
4. mount 的路径存在性用 `arkrtos_vfs_app_stat_meta` 判（失败 `-ENOENT`）；与 Linux `user_path_at` 一样**不要求是目录**（WSL `mount("none","/etc/passwd",...)` → EPERM）；不校验挂载点占用/是否已是挂载点（无挂载命名空间）。
5. mount flags：先剥 MS_MGC 魔法（`(flags & 0xffff0000)==0xc0ed0000` → 清高 16 位），再 `MS_NOUSER(0x80000000)` → `-EINVAL`；WSL 6.18 对 >32 位 flags 实测 `-EINVAL`，本批按 WSL 读数实现 `flags >> 32 != 0 → -EINVAL`。6.12/7.3 上游 `path_mount` 源码未见该高位检查，差异来源未查明（只影响 >32 位的非法 flag 组合，正常 32 位 flags 一致）。判序：type/dev/data 拷贝 → 路径存在性 → flags → `-EPERM`（WSL 不存在路径 + MS_NOUSER → ENOENT）。
6. umount2：flags 形参按 Linux `ksys_umount(int flags)` 语义截断到 32 位判白名单；白名单 `MNT_FORCE(1)/MNT_DETACH(2)/MNT_EXPIRE(4)/UMOUNT_NOFOLLOW(8)` 越界 `-EINVAL`（在路径之前）；随后路径拷贝/解析/存在性。
7. chroot：路径拷贝/解析/存在性/类型（EFAULT/ENOENT/ENOTDIR）后判目录执行位：`(mode & 0x49)==0`（S_IXUSR|S_IXGRP|S_IXOTH）→ `-EACCES`（复用 `lx_access_core` 的 root 语义模型，WSL mode 0666 目录实测 EACCES），之后 `-EPERM`；不做 root/cwd 隔离状态切换，不修改任何任务字段。
8. 三号从 `s_lx_unsup[]` 移除（24→21 字面行），改由 `lx_dispatch` 的 `case LX_SYS_UMOUNT2/MOUNT/CHROOT` 进入各自处理函数（八档全编入，无档位守卫）；`lx_unsup_precheck` 的 umount2 分支删除（只留 swapon 白名单）。
9. 其余特权号保持 `-EPERM`：pivot_root(41)/vhangup(58)/acct(89)/init_module(105)/delete_module(106)/reboot(142)/swapoff(225)/finit_module(273)/kexec_file_load(294) WSL 实测第一判即 EPERM 且 Linux 源码首判为 capability 门；kexec_load(104) 按 6.12 `kexec_load_check()` 首判 `!kexec_load_permitted()` → `-EPERM`，WSL 因 CONFIG_KEXEC 未开回 ENOSYS 的差异记录在 §1.1。
10. `nfsservctl(42)`/`arch_specific_syscall(244)` 保持 `-ENOSYS`（`sys_ni_syscall` 同义）；`pkey_*`(288/289/290) 保持 `-ENOSYS`（LoongArch 无 `CONFIG_ARCH_HAS_PKEYS`，Linux 同义）；`shm*(194–197)` 非 SHM 档、`ptrace(117)` 非 FORK 档保留 `-ENOSYS`（档位性缺失）。
11. 三个号只做只读检查，失败或 `-EPERM` 都不写用户内存、不改 cwd/文件状态/挂载状态；`swapon(224)` 既有 flags 白名单 `-EINVAL` 先于 `-EPERM` 不变。
12. 错误码集合：mount → `-EFAULT`/`-EINVAL`/`-ENAMETOOLONG`(dir_name)/`-ENOENT`/`-EPERM`；umount2 → `-EINVAL`/`-EFAULT`/`-ENAMETOOLONG`/`-ENOENT`/`-EPERM`；chroot → `-EFAULT`/`-ENAMETOOLONG`/`-ENOENT`/`-ENOTDIR`/`-EACCES`/`-EPERM`。
13. T30 旧断言 `mount(a0=0, dir="", type="", flags=0) == -EPERM` 按新语义订正（空路径 `-ENOENT`，Linux 顺序也是 ENOENT）；T30 `reboot == -EPERM` 断言保持。
14. 本层不引入新的静态表/全局状态（无 RAM 增量）；不修改 `LX_SYS_*` 号定义、不改 syscall 号表语义。
15. 本批按用户指示**全部功能做完后统一测试**（实现 + 宿主用例 + 八档构建 + 三门禁 + 覆盖率 + 全量 `ci_gate.py --jobs 8`），一次性回填文档并逐文件 `git add` 提交推送；覆盖率基线 97.60 只升不降、不改阈值、禁 `--update`；不碰 17 个用户 WIP 文件，不 add `docs/api/Ark RTOS_API参考.md`；`kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、路线图、本判据文档保持纯 CRLF，`docs/README.md`/`docs/README.en.md`/`docs/已知限制.md`/`tools/coverage_gate.py` 保持纯 LF。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t78` 经 `call(c, T_NR_MOUNT, ...)`/`call5(c, T_NR_MOUNT, ...)` 等断言，VFS stat 用 `g_stat_rc`/`g_stat_mode` 桩，`g_stat_path` 核对传入路径）：
1. 号表：`s_lx_unsup[]` 24→21 字面行（39/40/51 三行移除）；`lx_dispatch` 三个 case 无档位守卫，八档全编入。
2. mount 字符串/数据拷贝：type 或 dev 指针在窗口外 → `-EFAULT`；data 非 NULL 且在窗口外 → `-EFAULT`；type/dev 在 cap 内无 NUL（64 字节）→ `-EINVAL`；NULL 的 type/dev/data 合法并进入后续判序。
3. mount 路径：dir_name 为 NULL/窗口外 → `-EFAULT`；"" → `-ENOENT`；`stat_meta` 失败（不存在）→ `-ENOENT`；普通文件或目录（`stat_meta` 成功）继续到 flags 判定。
4. mount flags：`MS_NOUSER(0x80000000)` → `-EINVAL`；`0x100000000`、`0x8000000000000000`、`0xdeadbeef00000000` → `-EINVAL`；`0xc0ed0000`、`0xc0ed0001` 剥魔法后不因高 16 位报错 → `-EPERM`；合法 flags（如 `0`/`0x40000000`）→ `-EPERM`；flags 判定在路径存在性之后（路径不存在 + `0x80000000` → `-ENOENT`）。
5. umount2 flags：非白名单（如 `0xdeadbeef`、`0x10`）→ `-EINVAL` 且先于路径（路径不存在 + 坏 flags 仍 `-EINVAL`）；白名单内（`0`/`1`/`2`/`4`/`8` 及其组合）继续。
6. umount2 路径：NULL → `-EFAULT`；"" → `-ENOENT`；不存在 → `-ENOENT`；相对路径按 cwd 解析；存在 → `-EPERM`。
7. chroot 路径：NULL → `-EFAULT`；不存在 → `-ENOENT`；普通文件 → `-ENOTDIR`；目录无任一执行位（`mode & 0x49 == 0`）→ `-EACCES`；目录有执行位 → `-EPERM`。
8. 相对路径与 cwd：三个号相对路径均走 `lx_path_resolve(LX_AT_FDCWD)` 接 cwd（空 cwd 即 `/`）；空路径 `-ENOENT`；路径超长（≥64 字节无 NUL）→ `-ENAMETOOLONG`。
9. 不产生副作用：三号调用前后用户内存不被写、cwd/文件状态不变；`g_stat_path` 收到归一后的绝对路径（如 `"/dir"`）。
10. 其余特权号保持：pivot_root(41)/vhangup(58)/acct(89)/init_module(105)/delete_module(106)/reboot(142)/swapoff(225)/finit_module(273)/kexec_file_load(294) 任意参数（含坏指针）仍 `-EPERM`；kexec_load(104) `-EPERM`；swapon(224) 坏 flags `-EINVAL`、合法 flags/坏路径 `-EPERM`。
11. ni/档位表保持：nfsservctl(42)、arch_specific_syscall(244)、pkey_mprotect(288)/pkey_alloc(289)/pkey_free(290) → `-ENOSYS`；非 SHM 档 194–197 `-ENOSYS`（SHM 档不适用）；非 FORK 档 117 `-ENOSYS`。
12. 反假绿——不得假成功：三个号任何成功路径都不得返回 0（无挂载/卸载/chroot 能力），最终仍 `-EPERM`；不得把 ENOENT/EINVAL/EACCES 折成 `-EPERM`；不得把 `-EPERM` 折成 `-ENOSYS`。
13. 反假绿——不破坏既有：T30 旧 mount 断言按新语义订正（空路径 → `-ENOENT`）；T30 reboot 断言保持 `-EPERM`；其余 T 批用例不回归。
14. 构建/门禁：八档 0 failed 且 0 告警；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 全量零告警；`icount_stack_gate` 10 passed / 0 failed；覆盖率并集 ≥97.60（禁 `--update`、不改阈值）。
15. 全量：`ci_gate.py --jobs 8 --timeout 2400` 中 `doc-index` 通过（`api-doc` 因 17 WIP 注释预期 stale 失败如实说明，`imx6ul-linux` 如再现既有 WIP 串口撕裂如实记录）；不碰 17 个用户 WIP 文件；换行约束同 §1.2 边界 15。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_MNT_*`/`LX_MS_MGC_*`/`LX_MS_NOUSER` 常量；`lx_mount_priv()`/`lx_umount2_priv()`/`lx_chroot_priv()` 三处理函数；`s_lx_unsup[]` 删除 39/40/51 三行（24→21 行）；`lx_unsup_precheck` 删除 umount2 分支（只留 swapon）；`lx_dispatch` 加三个 case。
- `kernelsrc/tests/test_linux_abi_host.c`：`T_NR_UMOUNT2`/`T_NR_CHROOT` 宏、`t_t78` 用例（含反假绿）与 main 接线；T30 旧 mount 断言订正。
- 路线图 §3/§3.2/§7 与 `docs/已知限制.md` 回填。

## 4. 实现附记（读数后事实订正，不改 §2 判据数值）

1. 宿主为 mingw32 32 位 x86（`unsigned long` 仅 32 位），`flags >> 32` 在 32 位宿主触发 shift-count-overflow/UB；实现改为 `(flags & ~0xFFFFFFFFul) != 0ul`（32 位宿主恒假，64 位 LA64 目标仍能捕获 >32 位 flags）。因此 §2 判据 4 的 `0x100000000`/`0x8000000000000000`/`0xdeadbeef00000000` 三个 >32 位用例在 32 位宿主不可表达，由 64 位目标编译面覆盖（WSL 读数已记 §1.1），宿主 `t_t78` 不构造该用例、不假绿。
2. §1.2 边界 13 的旧断言订正事实落点：`mount` 空路径旧断言在 T2f（非 T30），由 `-EPERM` 改为 `-ENOENT`；T30 旧 `umount2(NULL)` 由 `-EPERM` 改为 `-EFAULT`；T30 `chroot` 用例前补 `g_stat_mode = T_ST_IFDIR | T_ST_0755` 以保留 `-EPERM`（能力门终判）断言，语义与判据 13 一致。
3. 实测读数（2026-12-18）：八档宿主 default **12205**（较 T77 +56）/ socket **18316**（+56）/ 64 **17756**（+56）/ fork **12991**（+55，非 FORK 档 ptrace 断言不计）/ combo **18482**（+56）/ sigio **12205**（+56）/ sigio_socket **18497**（+56）/ sigio_64 **17937**（+56）checks、0 failed，八档构建 0 告警（仅既有 `ARKRTOS_IMAGE_SIGN_KEY` 重复定义提示）；覆盖率 13 档并集 **97.68%**（基线 97.60 保持、未 `--update`）；`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 322 TU 零告警；`icount_stack_gate` 10 passed / 0 failed；全量 `ci_gate.py --jobs 8 --timeout 2400` **141 passed / 2 failed / 0 skipped**（失败：`api-doc` 因 17 个用户 WIP 导致 `docs/api/Ark RTOS API参考.md` stale，预期失败不提交；`imx6ul-linux` 同 T74/T75/T76/T77 既有失败：`QEMU-A7-LINUX-GATE FAIL (reading)`，输出为 `[W] clobber round=84/85` 等既有数字，根因 `arkrtos_log.c` 在 17 个用户 WIP 清单内本批未改，按先例如实记录，非本批功能回归；其余 141 项含 `linux-abi-host`/`warn-clean`/`coverage-host`/`icount-stack`/`doc-index`/`single-address-source` 全过）。
