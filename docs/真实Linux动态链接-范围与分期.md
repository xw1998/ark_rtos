# 真实发行版 / musl 动态链接：范围与分期

> 载体：QEMU LoongArch64（`board/qemu_loongarch64`）。**QEMU 算上板，不是真机。**
> 样本工具链：`loongson-gnu-toolchain-8.3-…-loongarch64-linux-gnu-rc1.4`（glibc 2.27，与发行版同源）。
> 前置页：[真实Linux二进制-需求清单与差距](真实Linux二进制-需求清单与差距.md)（探针与六道门槛）、
> [动态链接与PT_INTERP](动态链接与PT_INTERP.md)（自研 `ld-ark.so` 一档）。

---

## 0. 裁定变更（2026-12-06）

2026-11-29 的裁定把「现成发行版二进制」与「真 musl 动态」登记为**口径边界**，
理由是「`PT_INTERP` 指向的 glibc `ld.so` 不在仓内」。2026-12-06 用户把这条边界
**打开**：Linux 程序兼容要按「真发行版二进制能跑」验收。

这一页不是把 11-29 的裁定抹掉，而是**在其上追加一条验收线**，并把工程路径写清楚：

| 档 | 内容 | 裁定后状态 |
| --- | --- | --- |
| 静态原生 ELF | 仓库自己编的 ELF，无 `PT_INTERP` | 已有读数，不动 |
| 静态发行版二进制 | 龙芯 glibc 工具链 `-static` 产物 | 已有读数（§5.3），不动 |
| 自带解释器动态链接 | 内核装**本仓** `ld-ark.so`，四种重定位 | 已有读数（门禁 13 项），不动 |
| **真发行版动态二进制** | `PT_INTERP=/lib64/ld.so.1` + glibc `libc.so.6` | **本轮打开，分 P1–P3** |
| **真 musl 动态** | `ld-musl-loongarch64.so.1` + `libc.so` | **本轮打开，分 P4（外部工具链依赖）** |

---

## 1. 路线结论：不是「让 ld-ark.so 去配 glibc」

前一页 §7 论证过「自研 ld.so 配 glibc」走不通，那条结论**不变**，且现在更清楚了：
把 glibc 的 `ld.so` 换成自研实现，要复刻符号版本匹配（`VERSYM`/`VERNEED`）、
IFUNC（`IRELATIVE` 装载期跑用户代码）、`RELRO` 保护、`rseq` 注册、`futex` 家族、
TLS 的 `DTPMOD`/`DTPREL` 与 `tcbhead_t`/`dtv` 布局——那是**换一套用户态契约**，
不是补缺口。

真发行版走的是**另一条**路，也是 Linux 自己的做法：

> 内核只把 `PT_INTERP` 指向的**真 `ld.so`** 装进用户地址空间，把
> `AT_PHDR`/`AT_BASE`/`AT_ENTRY` 等 auxv 铺对，然后跳到它的入口。
> 之后的重定位、符号版本、IFUNC、`RELRO`、依赖链、TLS 建块，全部由**glibc 的
> `ld.so` 自己**做——它本来就写在用户态。内核要做的只有两件事：
> **把它装进去**、**让它要得到的系统调用真的存在**。

这也正是本仓「内核与硬件解耦、只提供机制」的一贯做法：内核不重实现用户态装载器，
只在 ABI 上兑现 Linux 的约定。

---

## 2. 现状盘点（2026-12-06 实测）

### 2.1 真样本的事实（`readelf` 读数，不是估计）

| 对象 | 大小 | 关键事实 |
| --- | --- | --- |
| `hello_dyn.elf` | 20 464 B | `ET_EXEC`，`PT_INTERP=/lib64/ld.so.1`，`DT_NEEDED=libc.so.6`，`GLIBC_2.27`，`PT_TLS` 16/144，重定位 5×`R_LARCH_64` + 3×`JUMP_SLOT` |
| `ld.so.1`（glibc 2.27） | 153 248 B | `ET_DYN`，`PT_LOAD` 从 vaddr 0 起，`GNU_RELRO` 2 048 B，重定位 **57×RELATIVE + 8×JUMP_SLOT + 4×`R_LARCH_64` + 1×IRELATIVE**，动态段含 `VERDEF/VERSYM/RELACOUNT/GNU_HASH/PLTRELSZ` |
| `libc.so.6` | 1 571 208 B | 1 353 条重定位（`RELATIVE` 1 239、`R_LARCH_64` 68、`IRELATIVE` 20、`TLS_TPREL64` 17、`JUMP_SLOT` 9），`PT_TLS` 16/144 |

三件事直接决定分期：

1. **`ld.so.1` 有 1 条 `IRELATIVE`、8 条 `JUMP_SLOT`**。这些不是内核要做的事——
   内核把段装进去、跳到入口，`ld.so` 自己重定位自己、自己解析 JUMP_SLOT 到
   `libc`（它的 JUMP_SLOT 指向的正是 `libc` 里的函数）。这印证了第 1 节的路线。
2. **`ld.so.1` 153 248 B > 当前解释器窗口 64 KiB**（`ARKRTOS_ELF_INTERP_SIZE`）。
   这是硬墙，先要改窗口。
3. **`ld.so` 会自己去找 `libc.so.6`**：查 `DT_RUNPATH` → `LD_LIBRARY_PATH` →
   `/etc/ld.so.cache` → 默认目录。本仓 VFS 只有 `/mnt/ram` 一个卷，且
   `execve` 的 `envp` 目前恒为 `NULL`（`elf_build_stack()` 只铺 `NULL` 占位）。
   不给它 `LD_LIBRARY_PATH`，它找不到 `libc`——这不是能力问题，是**接口没通**。

### 2.2 内核侧已经有 / 还缺

| 项 | 现状 | 证据 |
| --- | --- | --- |
| `ET_DYN` + 装载基址（bias） | **已有** | `elf_measure_image(bias)` / `elf_load_interp()`：`ET_DYN` 装到 `ARKRTOS_ELF_INTERP_BASE` |
| `PT_INTERP` → 跳解释器入口 | **已有** | `elf_load_dynamic()`：`st->task_entry = interp.entry` |
| auxv | **已有 14 项** | `AT_PHDR/PHENT/PHNUM/PAGESZ/BASE/ENTRY/UID/EUID/GID/EGID/HWCAP/CLKTCK/SECURE/RANDOM/EXECFN`（`AT_RANDOM` 16 B 弱随机） |
| 解释器窗口 | **64 KiB，装不下 153 KiB** | `board/qemu_loongarch64/arkrtos_board_config.h:209` |
| `PT_INTERP` 的绝对路径 | **VFS 里不存在 `/lib64`** | 只有 `/mnt/ram` 一个卷，内核按 `PT_INTERP` 原样打开 |
| `execve` 的 `envp` | **恒 `NULL`**，不能传 `LD_LIBRARY_PATH` | `elf_build_stack()`：`envp[0] = 0` 固定写死 |
| Linux 系统调用 | 112 个号有 `case`（87 asm-generic + 25 ARM 别名） | `arkrtos_linux_abi.c` 的 `lx_dispatch()` |
| 按号直方图 | 有（`ARKRTOS_USE_LINUX_ABI_SYSSTAT`，16 槽稀疏表） | 未知号也计数并按 `-ENOSYS` 回 |

### 2.3 缺口不是猜的，是「按号直方图 + `-ENOSYS` 计数」列出来的

`ld.so` 起步要发的号，从 `lxstat` 里直接读，不预先写死一份「猜的清单」。
已知**候选**（`lx_dispatch()` 里目前没有 `case`，会回 `-ENOSYS`）：

| 号 | 名字 | 为什么 `ld.so`/`libc` 起步会要它 |
| --- | --- | --- |
| 78 | `readlinkat` | 解析 `/lib64/…` 符号链接、`/proc/self/exe` 一类 |
| 17 | `getcwd` | `_dl_*` 里解析相对 `DT_RUNPATH` / `$ORIGIN` |
| 291 | `statx` | 新 glibc 的 `fstat` 走 `statx` 回退（老 glibc 走 `newfstatat`，已有） |
| 261 | `prlimit64` | `NPROC`/栈限查询（glibc 自检） |
| 283 | `membarrier` | 新 glibc 的 `__libc_single_threaded` 维护（不实现也要能回 `-ENOSYS` 并降级） |
| 216 | `mremap` | `malloc` 大块重映射（`ld.so` 自己用 `mmap`，`libc` 运行期会用） |
| 98 | `futex` | **已有**，但只有 `WAIT/WAKE`；`ld.so` 用的是 0/1 两个 op，够用；`libc` 的 `pthread_once` 也用 0/1 |

**这张表是候选，不是结论**：P2 的门禁读数要求「未知号计数为 0」，
以实测直方图为准，缺哪个补哪个，不按估计批量加号。

---

## 3. 分期与判据

每一期的判据都是**读数**，不是「编得过」。

### 复现步骤：从 sysroot 到 QEMU 读数（P1/P3 通用，2026-12-06 实测走通）

这一节是「换一台机器照着敲就能复现」的最小序列，每一步都标了对应的坑。

**1. 建镜像（动态档）**

```sh
make -f example/qemu_loongarch64/Makefile clean        # 会 rm -rf build/，连下面那个 probe 头也删掉
mkdir -p build/qemu_loongarch64
printf '#define ARKRTOS_ELF_INTERP_ROOT "/mnt/ram"\n' > build/qemu_loongarch64/interp_root_probe.h
make -f example/qemu_loongarch64/Makefile -j8 WIN_VA=0x120000000 \
     EXTRA_CFLAGS='-DARKRTOS_USE_DYNLOAD=1 -DARKRTOS_LINUX_ABI_SYSSTAT=1 \
                   -DARKRTOS_USE_PAGING_FILEMAP=1 -DARKRTOS_USE_PAGING_DEMAND=1 \
                   -include interp_root_probe.h'
```

- `interp_root_probe.h` 不是多余的一步：**MSYS 会改写引号里的路径**，
  `-DARKRTOS_ELF_INTERP_ROOT=\"/mnt/ram\"` 到编译器手里已经是
  `C:/Program Files/Git/mnt/ram`。把宏写进头文件、再用 `-include` 带进来，
  路径只在 C 预处理器里展开，不经过命令行改写（`MSYS_NO_PATHCONV=1` 对这类改写无效）。
  宿主链接脚本里的 `-Wl,-rpath,/mnt/ram`、`-Wl,--dynamic-linker=/lib64/ld.so.1`
  同理，要走响应文件 `-Wl,@rpath.rsp` / `-Wl,@ldso.rsp`。
- `ARKRTOS_USE_PAGING_FILEMAP=1` 会联动出 `PAGES=1 && DEMAND=1`（`features.h`），
  文件映射（`mmap(PROT_*, MAP_PRIVATE, fd, off)`）才不会被 `-ENOSYS` 掉。
- `ARKRTOS_LINUX_ABI_SYSSTAT=1` 是**诊断档**：8 槽按号直方图 + 8 条失败回看环
  （号 / 返回值 / a0..a2），默认关时零体积。判据里的「零 `-ENOSYS`、`overflow=0`」
  全靠它读——glibc 卡住时只给一句 errno 文案，这四样才是能对上的证据。

**2. 宿主交叉编译真样本**

用龙芯官方 sysroot 里的 `loongarch64-linux-gnu-gcc` 链接一个最小动态程序，
`-Wl,@ldso.rsp`（内容 `--dynamic-linker=/lib64/ld.so.1`）、`-Wl,@rpath.rsp`
（内容 `-rpath,/mnt/ram`）走响应文件绕开上面的改写；`readelf -d` 应看到
`INTERP /lib64/ld.so.1`、`NEEDED libc.so.6`、`RPATH /mnt/ram`。
装进内核的每个文件都要签名（`ARKRTOS_USE_EXEC_SIGN=1` 时 `exec` 校验）：

```sh
python tools/sign_payload.py sign hello_p3.elf --out signed/hello_p3.signed
```

尾部 32 字节 HMAC 不在任何段/节里，装载器看不见它，所以 20 464 B 的可执行文件
签完是 20 496 B（实测值）。

**3. 送进 QEMU 跑**

`fs put` 是**设备侧**命令，宿主侧走 TCP chardev 的驱动是 `tools/realbin_run.py`：

```sh
python tools/realbin_run.py \
  --pre "mkdir /mnt/ram/lib64" \
  --put signed/hello_p3.signed:/hello_p3.elf \
  --put signed/ld.so.1.signed:/lib64/ld.so.1 \
  --put signed/libc.so.6.signed:/libc.so.6 \
  --cmd "ls -l /mnt/ram" \
  --cmd "exec /mnt/ram/hello_p3.elf" \
  --cmd "lxstat" --wait 30
```

两个必须记住的事实：

- **`--put` 的 guest 路径是卷内路径**（卷根 = VFS `/mnt/ram`）。写
  `/mnt/ram/lib64/ld.so.1` 会得到 `/mnt/ram/mnt/ram/...`，所以 `--put` 里写
  `/lib64/ld.so.1`，而 `--cmd`/`exec` 里写 `/mnt/ram/...`。
- **`fs put` 约 1.5–2 KB/s**（256 B 一个分块、每块一个 ACK）。`ld.so.1` 153 280 B
  + `libc.so.6` 1 571 240 B ⇒ 一次完整的 P3 约 **13 分钟**；而且 `drvblk.c` 的介质是
  `.bss` 里的 4 MB RAM 数组（`s_ram_nor`），**每次 QEMU 重启都要重传**，不能复用。
  所以 P3 的每一次跑都要先想清楚「这次要读哪几个读数」，不要靠反复重跑来试错。

### P0 范围与分期落纸（本轮，2026-12-06）

- 产物：本页 + 口径修订（§〇.2 / §六 / 索引）。
- 判据：`doc-index` / `encoding` / `format` 三项门禁过；文档内的数字全部能从
  `readelf` 或源码复算。

### P1 内核把真 `ld.so.1` 装进去（不改 syscall 表）

三件**最小**改动，每件都有独立判据：

| # | 改什么 | 判据 |
| --- | --- | --- |
| 1 | 解释器窗口 64 KiB → 256 KiB（`ARKRTOS_ELF_INTERP_SIZE`，板级；主镜像与解释器区间不重叠这条既有检查仍要过）→ P4 再扩到 **1 MiB**（musl 的那份 794 208 B 装不下 256 KiB） | `elf_check_range()` 不报重叠；153 248 B 的 `ld.so.1`、794 208 B 的 musl `libc.so` 都全段装进 `[interp_lo, interp_hi)` |
| 2 | `PT_INTERP` 的**根前缀** `ARKRTOS_ELF_INTERP_ROOT`（默认 `""`，空串时与现在逐字节同路径） | 空串档镜像与原来逐字节相同（`size` 三项相等）；非空档 `/lib64/ld.so.1` 解析到卷内文件 |
| 3 | `execve` 真传 `envp`（现在恒 `NULL`）：读 `envp` 数组、把字符串搬进用户栈、`envp[0..n]` 真填 | 夹具读 `envp` 得到期望值；空 `envp` 与现在逐字节相同 |

**P1 的达标线**：QEMU 上 `exec /mnt/ram/hello_dyn.elf` 能跑到 `ld.so` **自己发第一条
系统调用**，且 `lxstat` 里能看到它发的号（此时允许 `-ENOSYS`）。这条线证明
「装进去了、跳对了、auxv 对」，**不证明**程序能跑完——那是 P3。

**P1 实测（2026-12-06，QEMU LA64）**：`[ELF] /mnt/ram/hello_p3.elf: 148952 B, 2 segment(s),
entry 0x0000000120101180, sp 0x00000001203FC000, argc 1, task 6, space 1` —— 入口
`0x120101180` 正是 153 248 B 的 `ld.so.1` 装进 `INTERP_BASE`（`0x120100000`）之后的
`e_entry`（`0x1180`），栈顶落在窗口内。同一行证明「主镜像装好了、解释器装进去了、
入口跳解释器、auxv 铺完」。这一轮之后的 `lxstat` 里出现了 `ld.so` 自己发的号
（`brk`/`openat`/`newfstatat`/`mmap`/`mprotect`/`close`/`fstat`/`read`），达标。

### P2 按实测直方图补 syscall 面

- 判据：`[lxstat] overflow=0` 且**没有一条号回 `-ENOSYS`**（`lx_dispatch()` 的
  未知号分支计数为 0），同时每条新增号都有宿主断言（`test_linux_abi_host.c`）
  与一条 QEMU 读数。
- 顺序按实测出现顺序，不按 §2.3 的候选表；候选表只用于写测试的起点。
- 明确不做：`membarrier` 若只是「回 0」就能满足 glibc 的探测，就按**真语义**
  实现或按 `-ENOSYS` 让 glibc 降级——**不许**回 0 假装做过内存屏障（那是典型的
  「看似权威的错答案」）。

### P3 真 glibc 动态 hello 跑完

- 判据（四条同时成立，缺一条不算）：
  1. stdout 出 `hello from dynamic ...`（`printf` 走完 stdio 缓冲）；
  2. `direct write ok`（直接 `write(1,...)` 也通）；
  3. `exit code 3`（程序自己 `return 3`，不是被杀）；
  4. `[lxstat]` 零 `-ENOSYS`、`overflow=0`。
- 再加一条**反向判据**：把 `libc.so.6` 从卷里删掉，必须得到
  `[ldso]`/`[ELF]` 的明确失败（不是挂死、不是静默退出）。

**P3 实测（2026-12-06，QEMU LA64；四条判据逐条对上）**

| 判据 | 读数（串口原文） |
| --- | --- |
| ① `printf` 走完 stdio 缓冲 | `hello from real loongarch64 linux binary, argc=1` |
| ② 直接 `write(1,...)` 也通 | `direct write ok` |
| ③ 程序自己 `return 3` | `[ELF] /mnt/ram/hello_p3.elf: finished after 0 ms (space 1, exit code 3)` |
| ④ 零 `-ENOSYS`、`overflow=0` | `lxstat: handled=19 enosys=0 efault=0 other=4 mprotect=4`，槽表 12 个号、无 `overflow` 行 |

`lxstat` 的按号分布（真实发行版二进制，不是合成触发）：

```
  nr 214 brk x3 / nr 48 faccessat x1 / nr 56 openat x2 / nr 79 newfstatat x1
  nr  63 read x1 / nr 80 fstat x2 / nr 222 mmap x4 / nr 226 mprotect x4
  nr  57 close x1 / nr 29 ioctl x1 / nr 64 write x2 / nr 94 exit_group x1
```

`other=4` 与失败回看环的四条一一对应，逐条都是**正常的失败探测**、不是缺陷：

```
fail: last 4 of 4 negative returns (oldest first)
  nr  48 faccessat  ret -2 arg ffffff9c 2011c590 00000004   # ENOENT：探 /etc/ld.so.cache
  nr  56 openat     ret -2 arg ffffff9c 203fabb0 00080000   # ENOENT：库搜索路径
  nr  79 newfstatat ret -2 arg ffffff9c 203fabb0 203fac50   # ENOENT：同上
  nr  29 ioctl      ret -25 arg 00000001 00005401 203fb748  # ENOTTY：libc 探 stdout 窗口大小
```

**反向判据实测**（同一镜像，只传 `hello_p3.elf` + `ld.so.1`、不传 `libc.so.6`）：

```
/mnt/ram/hello_p3.elf: error while loading shared libraries: libc.so.6: cannot open
shared object file: No such file or directory
[ELF] /mnt/ram/hello_p3.elf: finished after 0 ms (space 1, exit code 127)

lxstat: handled=4 enosys=0 efault=0 other=9 mprotect=0
fail: last 8 of 9 negative returns (oldest first)
  nr  56 openat ret -2 ... / nr 79 newfstatat ret -2 ...（交替 8 条，全是 ENOENT）
```

不是挂死、不是静默退出：`ld.so` 自己打印了缺哪个库、以 127 退出，`lxstat` 里能看到
它按 5 次 `openat` + 4 次 `newfstatat` 逐条试过搜索路径（`other=9`），且 `enosys=0`
——内核没有把任何号糊过去。**这一条同时证明「跑通不是靠假成功」**：少一个依赖库，
立刻回到明确的失败。

**堆区缩到 1.875 MB 后的回归（2026-12-06）**：解释器窗口扩到 1 MiB 后，
窗内堆/库区从 2.625 MB 缩到 1.875 MB（`[+0x200000, +0x3E0000)`），而 glibc
`libc.so.6` 是 1 571 208 B，只剩 394 872 B 给 `brk`——所以这条必须重跑，不能靠
「大小算得下」代替。实测读数与扩充前逐条一致：

```
direct write ok
hello from real loongarch64 linux binary, argc=1
[ELF] /mnt/ram/hello_p3.elf: finished after 0 ms (space 1, exit code 3)
lxstat: handled=19 enosys=0 efault=0 other=4 mprotect=4
  nr 214 brk x3  nr 48 faccessat x1  nr 56 openat x2  nr 79 newfstatat x1
  nr  63 read x1  nr 80 fstat x2  nr 222 mmap x4  nr 226 mprotect x4
  nr  57 close x1  nr 29 ioctl x1  nr 64 write x2  nr 94 exit_group x1
```

`brk` 三次都成功、`other=4` 仍是四条正常的失败探测，与旧读数一致。夹具在
`example/qemu_loongarch64/elf/glibc/hello_glibc.c`（同样不进常规镜像）。

### P4 musl 动态（2026-12-06 跑通，读数如下）

**达标读数**（QEMU LA64，`exec /mnt/ram/hello_musl.elf`）：

```
hello from musl loongarch64, argc=1
direct write ok
[ELF] /mnt/ram/hello_musl.elf: 794369 B, 3 segment(s), entry 0x00000001201C5730,
      sp 0x00000001203FC000, argc 1, task 6, space 1
[ELF] /mnt/ram/hello_musl.elf: finished after 0 ms (space 1, exit code 3)
lxstat: handled=10 enosys=0 efault=0 other=0 mprotect=2
  nr  96 set_tid_address    x1
  nr 214 brk                x2
  nr 222 mmap               x1
  nr 226 mprotect           x2
  nr  29 ioctl              x1
  nr  66 writev             x1
  nr  64 write              x1
  nr  94 exit_group         x1
```

四条判据与 P3 同口径：① 程序自己的两行 stdout 出现；② 退出码是被测源码的
`return 3`；③ `enosys=0`、`efault=0`——内核没有把任何号糊过去，也没有错误路径；
④ 入口 `0x1201C5730` = `INTERP_BASE(0x120100000)` + musl `libc.so` 的 `e_entry`
（`0xc5730`），证明跳的是写进去的那份、不是残帧。`handled=10` 恰好是 musl
动态 hello 的全部 syscall 面（`set_tid_address/brk/mmap/mprotect/ioctl/writev/
write/exit_group`），比 glibc 的 4 条更宽——`mprotect` 两次是 musl 装载器把
自己与 libc 的 RELRO 段改回只读。**没有 `-ENOSYS` 要补**，P2 的 syscall 面
对 musl 这一档也是够的。

**一个必须记住的几何事实**：musl 的 `libc.so` 就是 `ld-musl-loongarch64.so.1`
（同一个文件，装两次），本仓自建 + strip 后 **794 208 B**；glibc `ld.so.1` 只有
153 248 B。原来的 256 KiB 解释器窗口装不下 musl 那一份，`exec` 只回
`dynamic interpreter missing or unusable (PT_INTERP)`（`rc=-9`），看不出是窗口
小。**2026-12-06 把 `ARKRTOS_ELF_INTERP_SIZE` 从 256 KiB 改成 1 MiB**（几何见
[QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.12.0），glibc 与 musl 两档
在同一个窗口下都复跑过。

**工具链配方（可复现，本机实测）**：机器上没有 `loongarch64-linux-musl-gcc`，
用 `zig cc -target loongarch64-linux-musl`（zig 0.15.1）+ gitee 镜像的 musl
源码自建。三处必要修补，全部在**源码树内**、不进内核、不进仓库：

1. `configure --target=loongarch64 CC="zig cc -target loongarch64-linux-musl"
   AR="zig ar" RANLIB="zig ranlib" --prefix=<out>`；
2. musl 的 `.s`/`.S` 汇编规则要显式 `-x assembler-with-cpp`（`zig cc` 走 clang，
   不预处理 `.s` 就不展开 `src/fenv/loongarch64/fenv.S` 里的 `#define FCSR $fcsr0`，
   报 `invalid operand for instruction`）；
3. `lib/libc.a` / `lib/libc.so` 的链接命令行在 Windows 上超过 32 KB，
   改成响应文件：`find obj/src -name '*.o' > libc.a.rsp` + `zig ar rc … @libc.a.rsp`，
   `libc.so` 同理用 clang 的 `@rsp`；`make LDFLAGS=-s` 顺手把符号表去掉
   （4 067 272 B → 794 208 B，`fs put` 约 2.3 KB/s，这一条省 25 分钟）。

**2026-12-10 本机改走原生 gcc 8.3 交叉（更直接，推荐复现）**：`D:\AItools`
已有 `loongarch64-linux-gnu-gcc` 8.3（龙芯 GNU 工具链），不必再用 zig 自举：

```sh
cd /d/AItools/src/musl-1.2.5
CROSS_COMPILE=loongarch64-linux-gnu- CC=loongarch64-linux-gnu-gcc \
  ./configure --target=loongarch64-linux-musl --prefix=/d/AItools/musl/loongarch64
make CC=/d/AItools/tmp/ldwrap.sh AR=/d/AItools/tmp/arwrap.sh -j8   # 见下两条
type make install
```

两处必须的 `@rsp` 包装（根因与 zig 那套一样，只是换成本地 gcc/ar）：

1. `libc.so` 要链接 1340+ 个 `.o`，命令行超过 Windows 32 KiB：`ldwrap.sh` 把
   `"$@"` 逐行写进 `D:/AItools/tmp/gccargs.rsp` 再 `exec loongarch64-linux-gnu-gcc @rsp`；
2. `ar` 同样超长：`arwrap.sh` 把操作符（`rc`）留在命令行、其余进 `arargs.rsp`，
   再 `exec loongarch64-linux-gnu-ar "$OP" @rsp`；
3. `PATH` 里要能找到 MSYS2 的 `make`（`/d/AItools/msys2/msys64/usr/bin`），并把
   `TEMP/TMP/TMPDIR` 指到 `D:/AItools/tmp`（MSYS2 make 会把继承来的
   `TEMP/TMP` 从子进程环境里剥掉，从 bash 直接跑 make 时 gcc 会退到
   `C:\Windows` 建临时文件失败；直接用 `python -c "subprocess.call([...])"`
   或给 make 传 `TEMP=... TMP=...` 命令行变量即可）。

产物：`lib/libc.so` **870 032 B**、`lib/libc.a` 4 726 384 B、`bin/musl-gcc`，安装落点
`D:/AItools/musl/loongarch64`；`env.sh` 已导出 `ARKRTOS_MUSL_LA64` 指向它，门禁脚本
的候选列表也加了这一路径。

产物用自己的 musl 头 + crt 交叉编译：

```sh
zig cc -target loongarch64-linux-musl -O2 -nostdinc -ffreestanding \
  -I<musl>/arch/loongarch64 -I<musl>/arch/generic -I<musl>/src/include \
  -I<musl>/src/internal -I<musl>/obj/include -I<musl>/include \
  -dynamic -L<musl>/lib -Wl,--image-base=0x120000000 hello.c -o hello_musl.elf
```

`readelf -l/-d` 应看到 `INTERP /lib/ld-musl-loongarch64.so.1`（本仓探针用
`/lib/libc.so`，两者都指向同一份文件，省一次 794 KB 传输）与 `NEEDED libc.so`。
装载时 `--put …:/lib/libc.so`，`exec /mnt/ram/hello_musl.elf`。

**吞吐根因：QEMU 16550 的 FCR 接收触发档位（2026-12-10 修）**：这套门禁要把
870 KB 的 `libc.so` 用 `fs put` 塞进 guest，原来实测只有 **约 300 B/s**（256 B 一块
耗时 1.43 s），光上传就要 80 分钟。板子本身不慢（boot→prompt 0.1 s、prompt 往返
2–14 ms），慢在**收方向**：QEMU `hw/char/serial.c` 的 `serial_can_receive()` 在
FIFO 打开时按 `s->fcr & 0xC0` 取接收触发档位（`0x00→1`、`0x40→4`、`0x80→8`、
`0xC0→14` 字节），而 QEMU 四块板原来只写 `FCR=0x01`（只开 FIFO）⇒ itl=1 ⇒
**每次只推 1 字节**；本板是轮询收（IER=0），接收速率被钉死。改成
`FCR = 0x01 | 0xC0`（开 FIFO + 档位 14）后同一测试 **7 426 B/s（24×）**，870 KB
从 ~80 分钟降到 ~2 分钟。`board/qemu_loongarch64|loongarch32|riscv32` 三块板同步
修正（同一 QEMU 串口模型、同样轮询收）。

**门禁**：`tools/realbin_musl_gate.py`（`ci_gate` 里叫 `musl-dyn`）把上面这套
按五条判据串起来跑——`interp-window`（libc.so ≤ `ARKRTOS_ELF_INTERP_SIZE`，
打印余量百分比）、`fixture`（用 zig cc 现编仓内夹具，核对 `PT_INTERP` /
`DT_NEEDED` / 最低 `PT_LOAD` 在窗口内）、`kernel`（动态档镜像构建）、
`entry`（`e_entry = INTERP_BASE + libc 的 e_entry`）、`exec`（四条串口读数）。
夹具是 `example/qemu_loongarch64/elf/musl/hello_musl.c`。缺 zig 或缺自建
musl sysroot（`ARKRTOS_MUSL_LA64`，本机 `D:/AItools/musl/loongarch64`，也认
`D:/tmp/musl-out`）时打印
`MUSL-DYN-GATE SKIP: <原因>` 并退出 0——不伪造 PASS。

**一个踩过的坑（写夹具时记住）**：musl 的 `stdio.h` 把 `stdout` 展开成隐藏符号
`__stdout_FILE`（`readelf -s libc.so` 的 `.dynsym` 里只有 `stdout`），所以
`fflush(stdout)` 会让 lld 报 `undefined hidden symbol: __stdout_FILE`。夹具里
不调 `fflush`，靠进程退出时 libc 自己 flush；`printf` 本身不引用该符号。

**仍未做**：静态 musl 的独立读数（同工具链能出，本轮只跑了更强的动态那条）、
ALPINE/Debian 整包（§4 已定不做下载）。

---

## 4. 外部依赖与边界

| 依赖 | 状态 | 不满足时的处置 |
| --- | --- | --- |
| 龙芯 glibc 工具链（含真 `ld.so.1`、`libc.so.6`） | **本机已有**（`D:/tmp/la64linux/…rc1.4`） | — |
| LA64 musl 交叉工具链 | **已自建**（2026-12-06 zig cc / 2026-12-10 原生 gcc 8.3，两条配方见 §3 P4；本机落点 `D:/AItools/musl/loongarch64`） | 换机器重跑时先按配方构建到同一落点；`.ko`/发行版包仍不做 |
| 发行版镜像（Debian/Alpine 整包） | 没有，也**不下载** | 用同源工具链产物，路径可控、可离线复现 |
| 符号版本匹配 / IFUNC / RELRO 保护 | **由 glibc `ld.so` 自己做** | 内核不实现；内核只保证「装进去 + syscall 在」 |
| `dlopen` 运行期加载 | 不在本期 | 属 `ld.so` + `libc` 的用户态行为，内核不参与 |

三条**写死的不做**：

1. 不改 glibc 的 `ld.so`，不 patch 发行版二进制（改一个字节就不是「真二进制」了）。
2. 不用内核去解析符号版本、不用内核跑 IFUNC。
3. 不在 `ld.so` 还没跑起来的阶段声称「动态链接兼容」——P1 达标线只说明装进去了。

---

## 5. 假绿防护（这条最容易出错）

| 看起来像成功 | 实际是什么 | 怎么防 |
| --- | --- | --- |
| `exec` 后串口没输出、任务也没了 | `ld.so` 在第一次 `mmap`/`openat` 上挂了 | 必须看 `[lxstat]`：零号 = 没跑；有号 + `-ENOSYS` = syscall 缺 |
| 程序退出码 0 但没有 `hello` 行 | `ld.so` 走了 `exit(0)` 的错误分支 | 判据钉死 `exit code 3`（源码 `return 3`） |
| `[lxstat]` 只有 6–7 个号 | 只跑了 `ld.so` 的自重定位，没进 `main` | 四条判据同时判 |
| 删掉 `libc.so.6` 仍然「成功」 | 内核把空文件当成功装载 | 反向判据：必须有明确失败 |

---

## 6. 与既有页面的关系

- [真实Linux二进制-需求清单与差距](真实Linux二进制-需求清单与差距.md)：探针与六道门槛的账本；
  其 §7「为什么不自研 ld.so 配 glibc」**结论不变**，本页是**另一条路线**。
- [动态链接与PT_INTERP](动态链接与PT_INTERP.md)：自研 `ld-ark.so` 一档（13 项门禁），
  与真 `ld.so` 是两档，读数不许混读。
- [欠账盘点](欠账盘点.md) §〇.2 / §六：口径按本页更新。
- [已知限制](已知限制.md) 第 46 行：Linux ABI 边界按本页更新。
