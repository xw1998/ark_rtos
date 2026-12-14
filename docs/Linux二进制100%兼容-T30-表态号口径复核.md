# T30：27 条表态号口径复核（对内核 v6.6 源码逐条核 errno 与判序）

> 这一批**不改号、不补号、不做新的真实现**——T29 把 landlock 三号做成受限真实现后，
> 表态表 `s_lx_unsup` 里剩下的 27 条已经没有「本层机制够、能真做」的号了。
> 所以这一批只做一件事：**对着 Linux v6.6 源码，把每条表态号的「第一判是什么、errno 是不是
> 那一个、判序有没有写反」逐条核一遍**，写错的改正，口径说错的订正，核完推 gitee。
>
> 判据（起批前冻结）：本层答复必须与内核 syscall 入口函数体里**第一条 `return -E...` /
> 第一条门函数**对齐；排在这条之前的**入参白名单**（flags 掩码）也不能漏——漏了就是「判序
> 缺失」，即使最终 errno 看起来没错。

## 1. 为什么要核口径

表态表 `s_lx_unsup` 的每一行都是「本层不做这个号，给一个错误码」。错误码不是万能挡箭牌：
如果 Linux 在能力门**之前**先校验 flags（回 `-EINVAL`），我们却一律回 `-EPERM`，那就不是
「如实表态」，而是**把 `-EPERM` 当遮羞布掩盖判序问题**——用户拿着这个码去排错会排错方向。

逐条对 v6.6 源码核完，结论是：

- **25 条一致**：第一判本来就是能力门（capable/ns_capable/may_mount）或子系统未编，本层
  `-EPERM`/`-ENOSYS` 就是同义答复。
- **2 条判序有缺**：`umount2`(39)、`swapon`(224) 的**第一判是 flags 白名单**（在能力门之前），
  本层原表只回 `-EPERM`，漏了这个前置的 `-EINVAL` 分支 —— 本轮补上 `lx_unsup_precheck()`。
- **1 条口径说错**：`ptrace`(117)。T29 文档写「Linux 在 `CONFIG_PTRACE=n` 时对它自己就回
  `-ENOSYS`」，这是错的——ptrace 在 Linux 里永远编进内核（`kernel/sys_ni.c` 根本没有 ptrace
  条目，不存在 `CONFIG_PTRACE=n`）。本层回 `-ENOSYS` 是**本层能力缺口**，不是 Linux 的同义
  答复。errno 数值不变，但文档口径已订正。

## 2. 复核方法

- 源码版本：`torvalds/linux` **v6.6**，经 `fastly.jsdelivr.net/gh/torvalds/linux@v6.6/<path>`
  逐文件取（raw.githubusercontent / gitee mirrors / ghproxy 在本机均被拦）。
- 取到的关键文件：`fs/namespace.c`、`fs/open.c`、`kernel/reboot.c`、`kernel/module/main.c`、
  `kernel/kexec.c`、`kernel/kexec_file.c`、`mm/swapfile.c`、`kernel/ptrace.c`、`kernel/acct.c`、
  `kernel/sys_ni.c`、`ipc/shm.c`、`mm/mprotect.c`、`arch/loongarch/Kconfig`、
  `arch/loongarch/include/uapi/asm/unistd.h`、`include/uapi/asm-generic/unistd.h`、
  `include/uapi/linux/mount.h`、`include/linux/swap.h`。
- 判定口径：「第一判」＝syscall 入口函数体里第一条 `return -E...` 或它调用的第一个门函数；
  本层答复必须对齐这条；判在该条之前的入参白名单同样必须兑现其 errno。不解析路径、不做
  字符串拷贝的面，如实写进 §6 边界，不在代码里造假的 `-ENOENT`。

## 3. 逐条审计表（27 条）

图例：**答复**列是「本层逻辑与内核第一判对齐后的结果」；**结论**列「一致」＝原表无需改，
「已改」＝本轮补了前置判序，「订正」＝只改文档口径、errno 不变。

| # | 号 | 内核文件:函数 | Linux 第一判 | 判序在其后的判 | 本层答复 | 结论 |
|---|----|---------------|--------------|----------------|----------|------|
| 1 | `umount2`(39) | `fs/namespace.c:ksys_umount()` | `if (flags & ~(MNT_FORCE\|MNT_DETACH\|MNT_EXPIRE\|UMOUNT_NOFOLLOW)) return -EINVAL`（**第一行**） | `user_path_at`→`can_umount()`→`may_mount()`→`-EPERM` | 白名单内→`-EPERM`；出白名单→`-EINVAL` | **已改**（原来只回 `-EPERM`，漏 flags 前置） |
| 2 | `mount`(40) | `fs/namespace.c:ksys_mount()`→`do_mount()` | `copy_mount_string` 参数校验（`-EFAULT`/`-ENAMETOOLONG`），`path_mount` 内 `security_sb_mount`，`may_mount()`→`-EPERM` | 之后 `MS_NOUSER`(1<<31)→`-EINVAL`、其它 fs 特有校验 | `-EPERM`（本层不解析路径、不拷串，见 §6） | 一致 |
| 3 | `pivot_root`(41) | `fs/namespace.c:SYSCALL_DEFINE2(pivot_root)` | **第一行** `if (!may_mount()) return -EPERM` | 之后路径解析、`chroot_fs_refs` | `-EPERM` | 一致 |
| 4 | `nfsservctl`(42) | `include/uapi/asm-generic/unistd.h` / `kernel/sys_ni.c` | `__SYSCALL(__NR_nfsservctl, sys_ni_syscall)`（无实体实现） | 无 | `-ENOSYS` | 一致 |
| 5 | `chroot`(51) | `fs/open.c:SYSCALL_DEFINE1(chroot)` | `user_path_at` 路径解析（`-ENOENT`/`-ENOTDIR`/`-EFAULT`） | `path_permission`（`MAY_EXEC\|MAY_CHDIR`）→`-EPERM` | `-EPERM`（本层不解析路径，见 §6） | 一致 |
| 6 | `vhangup`(58) | `fs/open.c:SYSCALL_DEFINE0(vhangup)` | `if (!capable(CAP_SYS_TTY_CONFIG)) return -EPERM` | 之后遍历 tty 设备 | `-EPERM` | 一致 |
| 7 | `acct`(89) | `kernel/acct.c:SYSCALL_DEFINE1(acct)` | `if (!capable(CAP_SYS_PACCT)) return -EPERM` | 之后 `user_path_at`→`do_acct_process` | `-EPERM` | 一致 |
| 8 | `kexec_load`(104) | `kernel/kexec.c:SYSCALL_DEFINE4(kexec_load)` | `kexec_load_check`→`kexec_load_permitted`：`if (!capable(CAP_SYS_BOOT)) return -EPERM` | 之后拷段表、`machine_kexec` | `-EPERM` | 一致 |
| 9 | `init_module`(105) | `kernel/module/main.c:SYSCALL_DEFINE3(init_module)` | `may_init_module()`：`if (!capable(CAP_SYS_MODULE) \|\| modules_disabled) return -EPERM` | 之后 `copy_module_from_user` | `-EPERM` | 一致 |
| 10 | `delete_module`(106) | `kernel/module/main.c:SYSCALL_DEFINE2(delete_module)` | `if (!capable(CAP_SYS_MODULE) \|\| modules_disabled) return -EPERM` | 之后 `find_module`/`free_module` | `-EPERM` | 一致 |
| 11 | `ptrace`(117) | `kernel/ptrace.c`（**永编入，`kernel/sys_ni.c` 无此项**） | `PTRACE_TRACEME` 通常返回 0，其它请求走 `ptrace_check_attach` 等 | — | `-ENOSYS` | **订正**（本层能力缺口，非 Linux 同义答复） |
| 12 | `reboot`(142) | `kernel/reboot.c:SYSCALL_DEFINE4(reboot)` | `if (!ns_capable(CAP_SYS_BOOT)) return -EPERM` | 之后 magic 校验（`-EINVAL`）、cmd 白名单（`-EINVAL`） | `-EPERM`（本层不校验 magic，直接撞能力门，判序正确） | 一致 |
| 13 | `arch_specific_syscall`(244) | `arch/loongarch/include/uapi/asm/unistd.h` → asm-generic 保留号 | LoongArch 只 `#include <asm-generic/unistd.h>` + `__ARCH_WANT_SYS_CLONE/CLONE3`，244 落 `sys_ni_syscall` | 无 | `-ENOSYS` | 一致 |
| 14 | `swapon`(224) | `mm/swapfile.c:SYSCALL_DEFINE2(swapon)` | **第一行** `if (swap_flags & ~SWAP_FLAGS_VALID) return -EINVAL`（`SWAP_FLAGS_VALID=0x7FFFF`） | `capable(CAP_SYS_ADMIN)`→`-EPERM`、`user_path_at` | 白名单内→`-EPERM`；出白名单→`-EINVAL` | **已改**（原来只回 `-EPERM`，漏 flags 前置） |
| 15 | `swapoff`(225) | `mm/swapfile.c:SYSCALL_DEFINE1(swapoff)` | **第一行** `if (!capable(CAP_SYS_ADMIN)) return -EPERM` | 之后 `user_path_at`、查换出区 | `-EPERM` | 一致 |
| 16 | `fanotify_init`(262) | `kernel/sys_ni.c`（`COND_SYSCALL(fanotify_init)`） | 子系统未编档即 `sys_ni_syscall` | 无 | `-ENOSYS` | 一致 |
| 17 | `fanotify_mark`(263) | `kernel/sys_ni.c`（`COND_SYSCALL(fanotify_mark)`） | 同上 | 无 | `-ENOSYS` | 一致 |
| 18 | `finit_module`(273) | `kernel/module/main.c:SYSCALL_DEFINE3(finit_module)` | `may_init_module()`→`-EPERM`（**在 flags 校验之前**） | 之后 `if (flags & ~MODULE_INIT_IGNORE_MODVERSIONS...)`→`-EINVAL` | `-EPERM`（能力门先于 flags，判序正确） | 一致 |
| 19 | `userfaultfd`(282) | `kernel/sys_ni.c`（`COND_SYSCALL(userfaultfd)`） | 缺页上呼子系统未编档即 `sys_ni_syscall` | 无 | `-ENOSYS` | 一致 |
| 20 | `pkey_mprotect`(288) | `kernel/sys_ni.c`（`COND_SYSCALL(pkey_mprotect)`） | 未选 `ARCH_HAS_PKEYS` 即 `sys_ni_syscall` | 无 | `-ENOSYS` | 一致 |
| 21 | `pkey_alloc`(289) | `kernel/sys_ni.c`（`COND_SYSCALL(pkey_alloc)`） | 同上 | 无 | `-ENOSYS` | 一致 |
| 22 | `pkey_free`(290) | `kernel/sys_ni.c`（`COND_SYSCALL(pkey_free)`） | 同上 | 无 | `-ENOSYS` | 一致 |
| 23 | `kexec_file_load`(294) | `kernel/kexec_file.c:SYSCALL_DEFINE5(kexec_file_load)` | `kexec_file_load_permitted`：`if (!capable(CAP_SYS_BOOT)) return -EPERM`（**在 flags/fd 校验之前**） | 之后 flags 校验、fd 校验 | `-EPERM`（能力门先于 flags，判序正确） | 一致 |
| 24 | `shmget`(194) | `ipc/shm.c`（关档落 `sys_ni_syscall`） | `ARKRTOS_USE_PAGING_SHM!=1` 时子系统未编→`-ENOSYS` | 开档时 T21/T22 已真实现 | `-ENOSYS`（关档） | 一致 |
| 25 | `shmctl`(195) | 同上 | 同上 | 同上 | `-ENOSYS`（关档） | 一致 |
| 26 | `shmat`(196) | 同上 | 同上 | 同上 | `-ENOSYS`（关档） | 一致 |
| 27 | `shmdt`(197) | 同上 | 同上 | 同上 | `-ENOSYS`（关档） | 一致 |

> 合计：`-EPERM` 14 条（39/40/41/51/58/89/104/105/106/142/224/225/273/294）、`-ENOSYS` 9 条
> （42/117/244/262/263/282/288/289/290）、`-ENOSYS`（SHM 关档）4 条（194–197）。

## 4. 两处代码修正（判序补齐）

两处修正是同一类：**内核第一判是 flags 白名单、回 `-EINVAL`，排在能力门之前**，而本层原表
只回 `-EPERM`。补一个前置判序函数 `lx_unsup_precheck(num, p_ctx)`，放在号表分派的 default
分支里、`lx_unsup_lookup()` **之前**求值——先查 flags 白名单，出界回 `-EINVAL`，否则再落回
表白给出的 `-EPERM`/`-ENOSYS`。

### 4.1 `umount2`(39)

```
LX_MNT_FORCE = 0x1, LX_MNT_DETACH = 0x2, LX_MNT_EXPIRE = 0x4, LX_UMOUNT_NOFOLLOW = 0x8
LX_UMOUNT_FLAGS_VALID = 0xF
if (arg1 & ~LX_UMOUNT_FLAGS_VALID) return -EINVAL;   // 对齐 ksys_umount 第一行
```

`umount2(target, flags)` 的 flags 在 arg1。白名单外（如 bit4、bit31）→`-EINVAL`；白名单内
→ 继续落回 `-EPERM`（本层 `may_mount()` 恒假、caps 全 0）。`target==NULL` 在白名单内时仍
回 `-EPERM`——因为本层不解析路径（内核会在 `user_path_at` 对 NULL 回 `-EFAULT`，见 §6）。

### 4.2 `swapon`(224)

```
LX_SWAP_FLAG_PRIO_MASK=0x7FFF, LX_SWAP_FLAG_PREFER=0x8000,
LX_SWAP_FLAG_DISCARD=0x10000, LX_SWAP_FLAG_DISCARD_ONCE=0x20000,
LX_SWAP_FLAG_DISCARD_PAGES=0x40000
LX_SWAP_FLAGS_VALID = 0x7FFFF
if (arg1 & ~LX_SWAP_FLAGS_VALID) return -EINVAL;    // 对齐 SYSCALL_DEFINE2(swapon) 第一行
```

`swapon(path, flags)` 的 flags 在 arg1。白名单外（如 bit19、bit31）→`-EINVAL`；白名单内
→`-EPERM`（`capable(CAP_SYS_ADMIN)` 恒假）。

这两处改动**不改任何号的数值、不新增 Kconfig**——整族仍落在 `arkrtos_linux_abi.c` 一个模块
里，模块即裁剪单位；`-EINVAL` 分支也编进同一个 TU，关档时随模块一起消失。

## 5. 一处口径订正（`ptrace`）

T29 文档曾写「Linux 在 `CONFIG_PTRACE=n` 时对它自己就回 `-ENOSYS`」。**这是错的**：
`kernel/sys_ni.c` 里根本没有 `ptrace` 的 `COND_SYSCALL` 条目，ptrace 永远编进内核，不存在
`CONFIG_PTRACE=n` 这一档。本层因缺「进程停止/继续/单步 + 跨地址空间读写」这套机器而回
`-ENOSYS`，这是**本层能力缺口**，不是 Linux 的同义答复。errno 数值保留 `-ENOSYS`（不伪装可做），
但 T29 文档与本文档口径已按此订正。

## 6. 诚实边界（本层不解析路径时，能力门答复优先）

内核里有几个号（`mount`/`chroot` 等）在能力门之前先做 `user_path_at` 路径解析，坏路径会先回
`-ENOENT`/`-ENOTDIR`/`-EFAULT`。**本层不做用户路径解析与字符串拷贝**，所以：

- 对这类号，本层直接回能力门答复（`-EPERM`），**不**去造一个假的 `-ENOENT`/`-EFAULT`。
  这比「硬括一个假错误码」诚实——本层确实没走到路径那一步，而权限门在本层恒假，先撞的是它。
- `umount2`/`swapon` 的 flags 白名单**不涉及路径**，所以能也应当前置兑现（§4 已做）。

## 7. 读数与门禁

- 宿主（`test_linux_abi_host`，12 档全 `0 failed`，含本轮新增 `t_t30` 54 条断言）：
  default **3446**、select **3991**、socket **4451**、FORK **3602**、LP64 **3496**、
  filemap **3560**、futex **3881**、sched **3568**、sigio **3496**、off 档 `0 failed`、
  ARM 两档各 **124**。
- `arkrtos_linux_abi` 行覆盖并集 **97.61%**（基线 97.60，未 `--update`）。
- `linux_abi_gate` **14 passed / 0 failed**。
- `warn_gate` **320 TU 零告警**。
- 全量 `ci_gate --jobs 1`：主工作树上 **142 passed / 1 failed / 0 skipped**，唯一红项是
  `icount-stack` 里 `[fork] socket round trips do not cost a wait slice (< 800 ms)`（同镜像连跑
  3 次都读 **4662 ms**）。这条判据的计时窗口是 `linux_fork.c` 里的 `tm0`，而它取在「等 lwip
  起来的 `socket()` 重试循环」**之前**，所以量到的是「tcpip 就绪延迟」而不是往返本身。本批没有
  碰这个文件，对照实验也证明与 T30 无关：
  - `bb0f283` 干净检出：`icount_stack_gate` **10/10 通过**；
  - `bb0f283` + 本批内核改动（只 `arkrtos_linux_abi.c`）：**10/10 通过**；
  - 再加上未提交的 `linux_fork.c` 两行诊断打印：**4662 ms** 稳定复现；去掉其中一行（或再加
    两行调试打印）就回到 **55 ms** 通过 —— 同一镜像确定，换一行代码就翻面，属「就绪等待落进
    计时窗口」的相位敏感，不是内核回归，也不改 800 ms 判据。
- `api-doc` 这一项的口径要说清：HEAD 里 `arkrtos_port.c` 的 `@details` 已经写成「引导核」，
  而 `docs/api/Ark RTOS_API参考.md` 没跟着重生成 —— 所以**干净检出**上这条是红的；
  主工作树能过，是因为未提交的 `arkrtos_port.c` 恰好把注释改回了旧措辞。与本批无关，
  需要一次 `tools/gen_api_doc.py --md` 后单独提交。

## 8. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`：新增 `lx_unsup_precheck()` 与 flags 常量、default 分支
  接入；27 条表态表编号与 errno 不变。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t30`（每条表态号真打一次，钉住 flags 判序
  与各条 errno）。
- `docs/Linux二进制100%兼容-T29-landlock-选型与判据.md`：订正 ptrace 口径。
- `docs/Linux二进制100%兼容-口径与路线图.md`：§3/§3.1/§4 补 T30。
- `docs/README.md`、`docs/README.en.md`：加 T30 索引。
