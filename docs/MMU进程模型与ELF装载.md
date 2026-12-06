# 像 Linux 一样跑可执行文件：ELF64（MMU 档，M1）与 ELF32（PMP 档，U-4）

**[简体中文](MMU进程模型与ELF装载.md) | English([MMU进程模型与ELF装载.en.md](MMU进程模型与ELF装载.en.md))**

## 0 一句话

带 MMU 的后端（页表后端，LA64 已实测；LA32 是 MCU 档、无 MMU，不在本页范围）现在可以

```
mark@arkrtos:~$ exec /mnt/ram/hello one two
mark@arkrtos:~$ /mnt/ram/hello direct          # 也可以直接敲路径
```

——跑的是一个**原生 ELF64 可执行文件**，不是先转成某种裸镜像再跑。这正是 Linux
的可执行文件格式本身（Linux 的 `./prog` 也是 `PT_LOAD` + 跳 `e_entry`）。

M1 交付的是「**文件即程序**」+ Linux 入口约定（`sp→argc/argv`）+ 单实例；**没有**
交付「进程」。后续两轮把其中两格补上了：U-1 给每个 App 一块自己的地址空间
（空间号即帧号，VA 恒 `0x02000000`），U-2 让同一个 VA 上能**并发**跑两个实例
（装载器按空间记台账、延迟换窗口，均 QEMU LA64 实跑）。U-3 三阶（页帧池 →
页级窗口 → 按需缺页）、空间回收（`arkrtos_paging_space_release`，先撤窗口条目
再还帧）、`copy_from_user`、退出码通道、页替换（U-16）也都补上了；`wait <task id>` 与 `main` 返回值转码也于
2026-11-17 补上（shell 侧 20 ms 轮询 + `app_sdk` 的 `arkrtos_app_exit`，**不是** POSIX
`wait()`：无父子、无僵尸队列）。ASID（U-7）也于同日补上（`ARKRTOS_USE_PAGING_ASID`，
缺省关；开档后每个空间一个 ASID + 一条独立 STLB way，切空间只写一次 `CSR.ASID`），
见 §6 欠账表与 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.28。
PT_TLS（静态线程指针，U-17）的**静态通路**也于 2026-11-20 补上：开关
`ARKRTOS_USE_ELF_TLS`（缺省关），装载器读段、铺 `tdata`、清 `tbss`、把 `$r2`
指过去，QEMU 读数 `exit code 3`；**没有** TCB、没有 TLS 重定位，见 §10。
**不得把「能并发跑两个实例」说成「Ark 有完整进程模型了」。**

适用范围写死：

* 已验证（64 位）：`qemu_loongarch64`（LA64，页表后端 + PLV3 窗口），QEMU 实跑，见 §5。
* 已验证（32 位）：`qemu_riscv32`（RV32IMAC，**无 MMU**，PMP + U 模式 + 独立可执行
  RAM 窗口），QEMU 实跑，见 §9（U-4，2026-11-17）。同一个 TU 按 port 的 `long`
  宽度选 ELF32/ELF64 字段表，不再是「只支持 64 位」。
* 不在本页范围：`qemu_loongarch32`（LA32）。它的支持面是 **MCU 级**（2026-12-02 裁定：
  市面上只有 MCU 级 LA32 芯片，没有带 MMU 的 LA32），跑 PLV0、不开分页、没有用户态，
  所以「每进程地址空间 / ELF 用户进程装载 / `app run` 固定窗口」这些 MMU 类机制在 LA32
  上**不提供**——这是口径，不是欠账。装载器算术与 RV32 同源这件事仍有编译面意义，
  但不得当成 LA32 的运行期结论。见 [已知限制](已知限制.md)「LoongArch32 的支持面只到 MCU 级」。

---

## 1 「跑 ELF」和「直接跑可执行文件」不矛盾

用户在评审时问的是「带 MMU 的不应该跑 elf 应该直接就是可执行文件吧」。两层要分开：

1. **文件格式层**：Linux 的可执行文件就是 ELF。内核 `execve()` 做的事是读 ELF 头、
   按 `PT_LOAD` 把段映射进新地址空间、把 `argc/argv/envp` 摆到栈顶、跳 `e_entry`。
   所以「直接跑可执行文件」= 「装载 ELF」。我们没有中间格式：`/mnt/ram/hello`
   就是 `loongarch64-newlib-elf-gcc` 直接链出来的 ELF64，磁盘上也没有转换产物。
2. **进程模型层**：Linux 体验的内核不是文件格式，而是**每进程独立地址空间**。
   M1 把段装进**唯一一块 2 MB 的 PLV3 静态窗口**（`0x02000000`）、单实例、
   程序必须按 `-Ttext=0x02000000` 链到这个固定基址。所以 M1 是「文件即程序」，
   **不是**「有进程」。U-1/U-2 之后每块空间各一块帧、可并发两个实例，但仍是
   静态窗口 + 固定基址，不是按需映射的进程。这条差距全部列在 §6。

一句话对答：**格式上我们跑的就是可执行文件（ELF）；差距在地址空间，不在格式。**

---

## 2 开关、窗口与互斥

| 项 | 值 | 位置 |
|---|---|---|
| 开关 | `ARKRTOS_USE_ELF`（Kconfig 符号，默认 `n`） | `config/kconfig/Kconfig.features` |
| 依赖 | `ARKRTOS_USE_VFS=1` 且 `ARKRTOS_USE_PRIV=1`，否则 `#error` | `arkrtos_elf.c` |
| 窗口 | `ARKRTOS_ELF_WINDOW_BASE` / `_SIZE`，缺失任一 `#error` | 板级配置文件 |
| LA64 QEMU 实测取值 | `0x02000000` / 4 MB（= `ARKRTOS_QEMU_APP_BASE` / `APP_SIZE`；2026-12-06 由 2 MB 扩上来，见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.12.0） | `board/qemu_loongarch64/arkrtos_board_config.h` |
| 宽 VA 档（2026-11-20） | 构建时 `make ... WIN_VA=0x120000000` 覆盖 `ARKRTOS_ELF_WINDOW_BASE`（板级是 `#ifndef` 兜底），内核链接基址与夹具基址一起抬；不传 `WIN_VA` 时镜像与行为一个字节都不变 | `example/qemu_loongarch64/Makefile` |

关档时：`arkrtos_elf.c` 整体编成空目标（`#if (ARKRTOS_USE_ELF == 1)` 包整文件），
`arkrtos_elf.h` 的每个接口返回 `-1`/`0`，shell 的 `exec` 命令与
`/path/prog` 回落都不注册。**体积与行为零变化**。

### 2.1 与 PLV3 探针任务互斥（明写的取舍）

装载窗口和「PLV3 特权隔离探针」用的是**同一块窗口**（现在是 4 MB，此前 2 MB）。两者不能同时跑：

* 打开 ELF 时，例程不注册探针任务，并且**在启动日志里明说原因**：
  `[PRIV] PLV3 probe task skipped: ARKRTOS_USE_ELF owns the app window`；
* 反过来，`ARKRTOS_USE_ELF=0` 时探针照旧（`main.c` 里由 `ARK_EXAMPLE_PLV3_PROBE`
  这一个宏统一改判，不让两处判断各自漂移）。

这是一条**可辩论的取舍**：探针证明的是"页表 + PLV 真的拦得住"，ELF 演示证的是
"文件能变成程序"。M2 把每进程页表做出来之后，两者才能同时在场（探针占一个进程、
ELF 程序占另一个）。

---

## 3 装载流程（两遍法，不分配任何新内存）

`arkrtos_elf_exec(path, argc, argv)`：

1. **读头**：`vfs_read_at` 读 64 B `Ehdr`，`elf_check_header()` 校验
   magic / `EI_CLASS=2`(64 位) / `EI_DATA=1`(小端) / `e_machine=258`(LoongArch) /
   `e_type=2`(`ET_EXEC`) / `e_phentsize=56` / `1<=e_phnum<=16`。
   出现 `PT_INTERP`（动态链接）在默认档下直接 `ERR_FORMAT`——M1 不支持加载器链；
   打开 `ARKRTOS_USE_DYNLOAD` 后改走解释器路径（2026-11-20，QEMU LA64 实跑：2 次
   `PASS` + `exit 105`，坏夹具 `exit 127`），见
   [动态链接与PT_INTERP](动态链接与PT_INTERP.md)。
2. **第一遍：只校验不写**。逐个 `PT_LOAD` 检查 `p_memsz>=p_filesz`、
   `[p_vaddr, p_vaddr+p_memsz)` 完整落在窗口的**可执行区**内、段数不超过 16。
   可执行区的顶不是 `stack_bottom`，而是 `upcall_base`（见 §3.0）。
   这一步的意义是**要么全装、要么一个字节都不写**（窗口里可能还留着上一次的残段，
   半装进去的程序比装不上更危险）。
3. **第二遍：真写**。`vfs_read_at` 逐段拷 `p_filesz`，再把 `p_memsz-p_filesz`
   这段（`.bss`）清零。
4. **建栈与 argv**（全部在窗口顶部，不碰内核堆）：
   `win_top` 往下写参数字符串 → 记 `addrs[]` → 构造 `argc / argv[argc] / envp[0]=0`
   数组 → `sp = argv_start`。字符串预算 `ARKRTOS_ELF_ARGV_SIZE = 16 KB`，
   参数上限 `MAX_ARGS=16`、单条 `MAX_ARG_LEN=256`。
5. **起任务**：`stack_bottom = argv_start - 32 KB`（用户栈底；它上方 8 KB 是
   upcall 区，属于内核），
   `arkrtos_task_register(entry, stack_bottom, 32 KB, 优先级 12, 0)`，
   然后把 `is_priv` 置 0（非特权）——**ELF 程序永远以 PLV3 跑**，
   它在窗口里写自己的 `.data`/栈，出窗口就撞 TLB。
6. **每空间一个实例（U-2，2026-11-17）**：台账是 `s_elf_task[ARKRTOS_PAGING_APPS_MAX]`
   + `s_elf_info[]`，`elf_slot_live(space)` 读它；挑空间只看台账不看地址（窗口 VA
   在所有空间里都是同一个值，不携带身份）。空间全占着才返回 `ERR_BUSY`；结束时
   （任务死亡检测）只清自己那一格。M1 的旧表述是「`s_elf_task != 0` 就 `ERR_BUSY`」，
   即全局只能有一个实例——U-2 把这个限制换掉了。分页档下段不再直接 `memcpy` 到
   窗口指针，而是先读进内核暂存 `s_elf_stage[4096]`，再切窗口 + 每 4 KB 拷进去。

### 3.0 窗口切分（2026-11-26：可执行区与用户栈之间多一段 upcall 区）

SEC-G08 M-08-1 把窗口从「三段」切成「四段」。upcall 区是**内核借用的**，
不是 App 的段：App 拿不到任何句柄，装载时清零。

```
[ win_base .. upcall_base )          可执行区（PT_LOAD 落点、入口都在这一段内）
[ upcall_base .. upcall_base+UPCALL_SIZE )  upcall 区（4 KB 对齐，默认 8 KB）
[ stack_bottom .. argv_start )        用户栈 32 KB（不变）
[ argv_start .. win_top )             argv/aux 区 16 KB（不变）
```

- 常量：`ARKRTOS_ELF_UPCALL_SIZE`（默认 8 KB）、`ARKRTOS_ELF_UPCALL_STACK`
  （默认 4 KB，即区尾那段桩栈）。两者都必须是 4 KB 的整数倍且栈小于整块，
  否则编译期 `#error`；窗口小到放不下时报 `ARKRTOS_ELF_ERR_LAYOUT`。
- **越界判据一个字都没改**：`elf_check_range()` / `elf_check_entry()` 的上限从
  `stack_bottom` 换成 `upcall_base`，于是「段不得覆盖栈」自动变成「段不得覆盖
  upcall 区」，upcall 区里的桩页不会被某个装进来的段悄悄盖掉。
- 读数（宿主 `test_elf_host.c`，`coverage_gate.py` 的 `elf` / `elfup0` 两档）：
  `info.upcall_base / stub_va / upcall_sp` 三个值随装载写出；upcall 区 4 KB 对齐、
  顶正好等于用户栈底、位在已装段之上、装载后整块全零；段落进 `upcall_base` 返回
  `ARKRTOS_ELF_ERR_LAYOUT`；`ARKRTOS_ELF_UPCALL_SIZE=0u` 档三个读数全 0、可执行区
  退回直接顶到 `stack_bottom`（回退档，逐条单独跑同一份用例）。
- **它现在还不放任何东西**：桩字节、upcall 线程与 `syscall 0x23` 是 M-08-2/3
  的事，本阶段只是把地址切出来并守住边界。设计见
  [SEC-G08-隔离执行-设计](SEC-G08-隔离执行-设计.md)。

### 3.1 入口约定：`sp` 指向 `argc`

与 Linux 同构：

```
sp -> [ argc ][ argv[0] ][ argv[1] ]..[ 0 ][ envp[0]=0 ]
```

**坑（必须写进写程序的人脑子里）**：`_start` 里不能是普通 C 函数直接读 `sp`，
因为编译器序言会先 `addi.d $sp,$sp,-128`。`hello.c` 用的垫片是：

```c
__asm__(".section .text._start,\"ax\"\n.globl _start\n.type _start, @function\n"
        "_start:\n  move $a0, $sp\n  bl hello_main\n1:\n  b 1b\n"
        ".size _start, .-_start\n.previous\n");
```

不这样写，用户程序拿到的是 `top-0x80`，`argc` 会读成 0。

### 3.2 与内核对话：SVC 参数块是 32 位字

内核的 SVC 协议是 **32 位字**（`ARKRTOS_SVC_ARG/RET/NUM` 全 `uint32`），
64 位程序必须自己用 `uint32 params[N]` 并**把指针截断到 32 位**（窗口与栈都在低 4 GB，
所以截断是安全的，但不是"可以随便传 64 位指针"）。踩过的坑：用
`unsigned long params[4]` 传设备名，内核按 `uint32*` 解，`p[1]` 读到高半字 0，
`open("ttyS0")` 返回 `-1`。改成 `uint32` 后 `dev_open rc=18874368 (0x01200000)`。

用到的服务：`ARKRTOS_SVC_DEV_IO(0x10)` 的 `OPEN/READ/WRITE/CTRL/CLOSE`，
`ARKRTOS_SVC_THREAD_CTRL(0x1B)` 的 `CREATE/SELF/EXIT`（`EXIT` 不带 code）。

---

## 4 shell 上的两个入口

| 形态 | 行为 |
|---|---|
| `exec <path> [args...]` | 装载并**等它跑完**（上限 `SHELL_EXEC_WAIT_MS=30 s`，每 20 ms 轮询一次），不是 Linux 的"替换自身" |
| 直接敲 `/path/prog [args]` | 命令查表未命中时由 `ark_shell_eval.c` 回落到 `exec`；只接 `/x`、`./x`、`../x` 三种形态，别的一律按"未知命令"报错 |

两者打印同一行装载摘要：

```
[ELF] /mnt/ram/hello: 1732 B, 2 segment(s), entry 0x02000000, sp 0x021FC000, argc 3, task 7
[ELF] /mnt/ram/hello: finished after 0 ms
```

`1732 B` 是**各 `p_filesz` 之和**，不是文件长度（文件 6344 B 里含符号前的对齐、
节头表、`.comment` 等不装载内容）。这个口径差被误判过一次"装载器少装了 4 KB"，
在此写死：**要判文件长度看 `ls`，要判装载量看这一行。**

---

## 5 实测记录（QEMU la64，2026-11-16）

### 5.1 三条入口全部跑通

```
[ELF] demo task id=4 (writes /mnt/ram/hello and runs it)
[ELF] write /mnt/ram/hello rc=0 size=6344
...
mark@arkrtos:~$ [ELF] exec rc=0
[hello] entry sp=35635200 argc=3          <- 35635200 = 0x021FC000
[hello] hello from an ELF64 program
[hello] argc=3
[hello] argv[0]=hello
[hello] argv[1]=world
[hello] argv[2]=42
[hello] bye
TASK:4599 task 7 exits (self kill)
[ELF] demo program finished after 20 ms; try: exec /mnt/ram/hello a b c
```

`exec /mnt/ram/hello one two` 与直接敲 `/mnt/ram/hello direct` 各跑一遍，输出同上、
argv 分别是 `one/two` 与 `direct`。另跑一轮连续 10 次 `exec`：11 次"任务退出"
（含演示任务自跑那一次）、11 个 `bye`、零 `FATAL`。

### 5.2 排障记录：第 2 次 `exec` 必崩 `KERNEL refill`——根因是软定时器栈

这条必须留在文档里，因为它看起来像装载器的 bug，实际上和装载器一点关系都没有。

**现象**（确定性复现）：

* 空跑 45 s 不崩；
* 走 shell 跑 `exec /mnt/ram/hello`，**第 2 次必崩**（第 1 次是演示任务自跑）：

```
TASK:4599 task 7 exits (self kill)
[LA64U] KERNEL refill (plv0) badv=0x01000000 era=0x0020b9d8 -> fatal
[Ark RTOS] FATAL: estat=0x000b0800 ecode=0x0000000b era=0x02000558 ...
```

**定位过程**（按决策力排序，前两条是否定证据）：

1. `ecode=0x0b/era=0x02000558` 是**上一次 `syscall` 留下的陈旧 ESTAT**（本移植把
   0xB 当 SYS，与 QEMU 的 `EXCCODE_SYS` 一致），不是崩溃现场；TLB refill 只更新
   `TLBRERA/TLBRBADV/TLBRPRMD`。真正的现场是 `badv=0x01000000 era=0x0020b9d8`。
2. 把 `era` 落到符号：`0x0020b9d8` 在 `hwsafe_find_fn` 的查表循环里，循环上界是
   `g_hwsafe_dev_n`。读出来 `dev_n = 2210696 (0x0021bca8)`——**一个代码地址**，
   而正常值是 0（`hwsafe: devs=0`）。于是循环一路走到未映射的 `0x01000000`。
3. `0x0021bca8` 在 `mdk_trace_event` 内。谁把**代码地址**写进了一个 `int32` 计数器？
   看 `.bss` 布局：`g_hwsafe_dev_n` 在 `0x304BA8`，正好是
   `g_hwsafe_dev[-1].fn` 的地址，也正好在 `arkrtos_timer_task_stack`（`0x304C30`，
   96 字 = 384 B）**下方 136 B**。
4. `task` 命令报任务 5（`prio=200` = 软定时器服务任务）`peak/low = 0x304C60`，
   即休眠前已用掉 336 B、只剩 48 B。它一旦被调度回来，第一个 tick 中断把
   **256 B 的陷阱帧写到 `sp-256 = 0x304B60`**，帧内第 18 个字正好落在 `0x304BA8`。

**根因**：LA64 的陷阱帧直接压在被中断任务的栈上，一帧 256 B；软定时器服务任务的
栈只有 384 B，峰值已用 336 B，一帧就吃穿并向下溢出 208 B，把紧邻的
`g_hwsafe_dev_n` 写成了它自己保存的一个返回地址。之后**下一次**有人调
`hwsafe_find_fn`（ELF 程序 `open("ttyS0")` 就会）才炸 —— 所以崩点看起来在第 2 次 exec。

**验证与修法**：

* 反证：把该栈临时放大 8 倍（768 字），连续 6 次 `exec` 无崩溃（96 字必崩）；
* 修法：`board/qemu_loongarch64/arkrtos_board_config.h` 与
  `board/qemu_loongarch32/arkrtos_board_config.h` 板级覆盖
  `ARKRTOS_TIMER_TASK_STACK_WORDS`（LA64 = 512 字 = 2 KB，LA32 = 256 字 = 1 KB），
  判据是「**峰值 + 一整个陷阱帧 + 四层处理链（4×128 B）**」还留余量；
* 修后：连续 10 次 `exec` + 直敲路径全部通过，`hwsafe: devs=0 owners=2`
  不再被写坏（此前 N 次运行里它一直是 `devs=2210696`）。

**可复用结论**：在这个移植里，**任何"会跑用户回调的小栈"都必须按
「峰值 + 陷阱帧 + 处理链」给足**，而不是按"这个任务自己只调两三个函数"给。
`arkrtos_config.h` 的 96 字默认是给 32 位端口（帧 128 B）留的，64 位端口一律要更大。

---

### 5.3 签名门（`ARKRTOS_USE_EXEC_SIGN`，2026-11-17）

`exec` 走的是"文件即代码"：谁把文件写进 `/mnt/ram`，谁就能在 PLV3 起一个任务。
`ARKRTOS_USE_IMAGE_SIGN` 只管 App 安装/升级路径，管不到这里。补上的开关是
`ARKRTOS_USE_EXEC_SIGN`（`depends on IMAGE_SIGN`，默认 **n**）：

- 格式：**文件 + 末尾 32 字节 HMAC-SHA256 tag**，tag 覆盖 `[0, len-32)`。
  ELF 按 `p_offset` 读段，尾部 32 字节不在任何段里，天然不参与装载，
  所以既有格式一个字都不用改。
- 校验点在**读 ELF 头之前**（`arkrtos_elf_exec` 参数检查之后）：格式错误
  不能盖住"这份文件没签名"这件事。为不把整份镜像读进 RAM，走流式
  `arkrtos_sign_payload_begin/update/end`，512 B 一块。
- 取文件长度用新增门面 `arkrtos_vfs_size()`：`lseek(END)` 的返回值在
  ramfs 与 littlefs 桥上约定不同（回新偏移 / 回 0），拿它当长度会静默偏掉。
- 失败码 `ARKRTOS_ELF_ERR_SIGN (-8)`，文案点名 `tools/sign_payload.py`。

QEMU LA64 实测（2026-11-17，同一次开机）：

```text
[ELF] write /mnt/ram/hello rc=0 size=6376           <- 6344 B 正文 + 32 B tag
[ELF] exec rc=0                                     <- 签名版照常起跑
[ELF] tamper check PASS (bad tag refused, rc=-8)    <- tag 末字节翻掉后被拒
```

反例文件不是"不存在的文件"或"格式坏的文件"：它与正例同一份内容，只有 tag
的最后一个字节被翻过，由 `tools/sign_payload.py tamper` 生成、与正例一起
编进镜像（`elf_demo.c` 每轮开机都拿它去 `exec` 一次）。这样"签名门开着"
才是被驱动过的，而不是文档里的一句话。

宿主的另一头是 `tools/payload_sign_gate.py`：用**真** `arkrtos_sign.c` 在宿主
上算 MAC，与 `tools/sign_payload.py`（hashlib）逐字节比对，一次性与流式两条
入口都要一致；并核「sign 幂等 / tamper 必拒 / 开档接线、关档零符号 /
`EXEC_SIGN=1 + IMAGE_SIGN=0` 必须编译期报错」。它已进 `ci_gate`（第 39 项）。

边界：这是**对称**方案（同一把预共享密钥），能读到设备密钥的人照样能签新
程序；设备只持公钥的信任链不在本轮范围内。

## 6 与 Linux 的差距（M2 欠账表）

| # | 差距 | 现状（M1） | 影响 | 归属 |
|---|---|---|---|---|
| U-1 | 每进程地址空间 | **机制已做（2026-11-17）**：每个 App 空间一条 App 窗口条目（PS=20），`arkrtos_mpu_set_app()` 在切到 App 任务时重写它；空间号即帧号（`space n → APP_BASE + n*APP_SIZE`，2 MB 时代是 2 MB 步进，2026-12-06 起 `APP_SIZE` = 4 MB），VA 恒为 `0x02000000` ⇒ 一个 App 连别的 App 的帧都叫不出来。板级 `ARKRTOS_PAGING_APPS_MAX` 缺省 1（默认档 `activate()` 立即返回，切换路径零变化）。ELF 装载落在**当前装着的那个空间**并把任务绑到同一空间 | **仍缺**：TLB shootdown（U-7 剩余半条，多核要 IPI，SMP 侧未到）；页帧分配器（U-3）、按需缺页（U-5）、页替换（U-16）、ASID（U-7）与 `copy_from_user`（U-6）均已补（见本表对应行） | 已收机制与分配器部分（QEMU LA64 实跑，见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.17 / §5.21–§5.26） |
| U-2 | 同 VA 多实例 | **已做（2026-11-17，QEMU LA64 实跑）**：装载器从「单实例」改成「每个空间一个活实例」（`s_elf_task[]` / `s_elf_info[]` + `elf_slot_live()`），`arkrtos_elf_exec_space()` 先挑空空间、装载期把窗口切过去、装完把内核任务原来的视图装回去；段不再直接 `memcpy` 进窗口，而是每 4 KB 经内核暂存 `s_elf_stage[4096]` 搬进去。**崩溃根因**：LA64 的 trap 帧与内联切换帧都压在**被换下任务自己的栈**上，而 App 栈就在 App 窗口 VA 里 —— `arkrtos_mpu_set_app()` 一进来就重写窗口条目，调用者的返回地址与 `s0` 槽下一句 `ld.d` 就读到另一个 App 的帧（实测 `era=0xcdcdcdcd` = 栈填充图样，PLV3 ADEF 停机）。修法：`arkrtos_port_paging_switch_to()` 在 `sp` 落在窗口内时只记 `s_pg_pending_space`，`.S` 的两条恢复路径在拿到目标帧之后、读帧之前先把 `sp` 换到恒等映射的 `la_switch_stack`（2 KB，`.bss`）再 `bl la_switch_prepare()` 补做 `activate` + PRMD 补写；`new_frame == old_frame`（调度器最终没切走）时清 pending 不切 | 读数：`pmap u2` 两个实例各在自己的空间里跑完并 `bye`、`pmap u2: PASS - two instances, two spaces, neither frame overwritten`、`pmap elf` 报 `space 0/1` 各 1732 B 且 `0 live instance(s)`、无 FATAL | M2 剩余部分见 U-3 |
| U-3 | 页帧分配器 + 页级窗口 + 按需缺页 | **三阶均已做（2026-11-17，QEMU LA64 实跑）**。第三阶（按需缺页，U-5）：开关 `ARKRTOS_USE_PAGING_DEMAND`（缺省 0，只靠 `EXTRA_CFLAGS=-DARKRTOS_USE_PAGING_DEMAND=1` 出独立镜像），`activate` 之后窗口是**空的**，第一次摸到某一对 8 KB 才经 `TLBRENTRY` 拿两帧、`tlbfill` 装一条 PS=12 条目并 `ertn` 回原指令重试；账本是 `s_pg_pair_pa[space][256]`（`s_pg_space_base` 在这一档恒 0）。三个只在实跑里暴露的形态：重填上下文只认 `CSR_TLBREHI/TLBRELO0/TLBRELO1`（写 `TLBEHI` 再 `tlbwr` 会装出 V=0 ⇒ 下次访问变 `TLBRET_INVALID` 走 eentry 判 PIS 致命）、`CSR.SAVE0` 在 QEMU 9.2.3 上读回 0、以及**不能拿要保存的寄存器当帧基址**（`$t0` → 改 `$r21`，保留寄存器）。`tlbfill` 的 way 是随机的（`get_random_tlb(0,7)`）⇒ 两条 MMIO 页搬进 MTLB `+12/+13`（避开动态 alias 的 `+3..+10`）。第一阶：板级给一段物理区间（`ARKRTOS_QEMU_FRAME_BASE 0x04000000` / `COUNT 2048` = 8 MB，位图 256 B），port 提供 `frame_alloc/free/total/used` 并在 `la_mmu_init()` 补一条 `PS=22` 恒等映射（否则帧在内核里不可触及）；分配只给**连续**段（first-fit、不整理），释放走「先全验证再改」，重复释放 -3、池外 -1。第二阶：每个空间从池里整块取 512 帧（2 MB），窗口铺成 **256 条 `PS=12` 条目**（一条管相邻两页），独占 STLB way 0；两条 UART 页改走固定 way 7 / 6 让开；切换 = 逐页 `invtlb` 512 次 + 重写 256 条 + 首末页抽查（末页期望是偶页基址 —— `lookup` 读回的是 TLBELO0）。新增 `arkrtos_paging_window_va()`（port 属性，shell 的 `pmap u1/u2/cu` 三处改读它，不再硬写 `0x02000000`）。| 开关 `ARKRTOS_USE_PAGING_FRAMES` / `_PAGES` / `_DEMAND`，**默认 0 时关档镜像逐字节不变**（固定 `SOURCE_DATE_EPOCH` 后比 `--strip-debug` 的镜像，哈希相同）；读数：页级档 `pmap frame` 报 `used=512`、`pmap look 0x02000000` 报 `ps=12`；按需档 `used=14`、`pmap look 0x02000000` 报 `no entry`（窗口为空是正确形态）；`pmap u1/u2/cu/test` 与 `utest 13/13`、`exec` 全 PASS。**空间回收已于同日补上**：`arkrtos_paging_space_release(space)` —— 页级档整块 512 帧还、按需档逐对 `frame_free(pa,2u)` 并销账；返回码 `0` 幂等/`-1` 越界或无 TLB 通路/`-2` 无帧池/`-3` 调用者站在窗口里（一个字节都不动）/`-4` 帧池拒绝；**顺序死定：先 `la_pg_drop_window()` 再还帧**，装载器 release 必须在 activate 之前；shell `pmap rel <n>` 打前后帧数；`paging_gate.py` 新增 U pin + 两条自检。QEMU LA64 实跑（§5.24）：`pmap rel` 512→0、空间号仍在而 frame=0、重新 activate 512、exec 后 `used=1024` 不再单调累加；`-3` 分支只有源码判据未实跑。**按需档细粒度读数已于 2026-11-21 补上**（`pmap pairs [space]`，见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.33）；ASID（U-7）已于同日补上（缺省关，见本表 U-7）；**页替换已于同日补上**（U-16，开关 `ARKRTOS_USE_PAGING_SWAP` 缺省 0，开档后池空改为换出一对 8 KB 再重试，见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.26） | 已收三阶（见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.21 / §5.22 / §5.23） |
| U-3a | 运行期动态映射（登记 MMIO 跨度） | **已做完（2026-11-17）**：`arkrtos_paging_map_span()` → port 的 `arkrtos_port_paging_alias()` → `tlbwr` 写 MTLB；仅内核 PLV0、4 KB 粒度、最多 8 对页；拒绝码 -1/-2/-3/-5 原样透出 | 驱动在 MMU 档下终于能登记静态表里没有的 MMIO 窗口；**App 可见**的动态映射仍属 U-1 | 已收（QEMU LA64 实跑，见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.16） |
| U-4 | `arkrtos_elf.c` 只支持 64 位 `long` | LA32（32 位）编出空目标（`#error` 保护） | LA32 后端暂时没有 ELF | M2 |
| U-5 | 缺页处理（按需换入） | **已做（2026-11-17，QEMU LA64 实跑）**：`ARKRTOS_USE_PAGING_DEMAND=1` 时窗口在 `activate` 后为空，缺页经 `TLBRENTRY` 装一对 8 KB（两帧 + 一条 PS=12）后 `ertn` 回原指令重试；refill 入口改用 `$r21` 当帧基址保存全部 GPR（按需档专用分支，关档逐字节不变）。**不区分 PLV**、**不还帧**、**页替换**只在开 `ARKRTOS_USE_PAGING_SWAP` 时接管池空（缺省仍落回原致命路径，见 §5.26） | 镜像仍必须整块装得下才跑得动（只是不再整块驻留）；与 U-3 第三阶同一条 | 已收（见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.23） |
| U-6 | `copy_from_user` 式的受控内核访问 | **已做完并验证（2026-11-17，QEMU LA64 实跑）**：`arkrtos_copy_from_user` / `arkrtos_copy_to_user`（+ `*_task` 变体 + 纯本体 `arkrtos_paging_user_copy`）按四条拒绝码返回 **-1 参数/回绕、-2 无用户窗口、-3 整段不在窗口内（写方向只认 RAM 窗口）、-4 装着的不是调用者的空间**；判据是整段而非首地址，非法指针不再让内核吃 refill | 非分页档（ARM/RV32）一律宏回退 `(-1)`，默认档体积逐字节不变；SVC 处理器仍用原布尔校验，未改成走 `copy_*`；无 fixup 表、无 copy-on-write | M2 |
| U-7 | ASID / TLB 批量失效 | **ASID 档已做（2026-11-17，QEMU LA64 实跑）**：开关 `ARKRTOS_USE_PAGING_ASID`（缺省 0；依赖 `ARKRTOS_USE_PAGING` + `_PAGES=1` + `_PRIV=1`，且 `APPS_MAX * LA_PG_WIN_WAYS <= 6`，不满足直接 `#error`）。空间 `s` → `ASID s+1`（0 留给内核默认视图）、way 段基址 `(s * LA_PG_WIN_WAYS) % 8`（4 MB 窗口 = 每空间 2 条 way：space 0 → way 0/1、space 1 → way 2/3）；`la_pg_install_space` 先切 ASID 再写 256 条（`tlbwr` 抄的是当时的 CSR.ASID），`activate` 只写一次 `CSR.ASID` 再**读回校验**首末两对（`tlbsrch`+`tlbrd`，缺了补铺），`space_release` 先切到该空间再撤条目，`la_pg_boot_map` 把默认视图设成 space 0，动态 MMIO 别名改带 `LA_PTE_G`（否则换空间后控制台读不动）。**实测（4 MB 双 way 几何）**：`pmap look 0x02000000` 在 space 0 / space 1 分别命中 `entry=0 ppn=0x04000000` / `entry=512 ppn=0x04400000`，`0x02100000` 则是 `entry=128 ppn=0x04100000` / `entry=640 ppn=0x04500000`（同一 VA 两个条目并存、且条目号 = way 段基址 + 窗口内序号；关档下是同一条被重写）；数据面同一 VA 在 space 0 读 `0x00150064`（运行中的 ELF 头）、在 space 1 读 `0x00000000`，在 space 1 写 `0xA5` 后 space 0 的同一 VA 仍是 `0x00`；`pmap pairs 1` = 512/512。跨命令读数会退回 shell 自己的空间（shell 是 space 0），所以要在同一行用 `;` 串命令。`pmap u1` 在开机 ELF 常驻时被拒（`arkrtos_elf_running()`）。稳态切换 34.35 µs/次（16 次 54960 ticks；**含两次读回校验**，单次 `csrwr` 的成本没有独立读数）—— 该数为单 way 几何下的历史读数，4 MB 双 way 版本轮无法计时（ELF 常驻），稳态不重装条目所以与 way 数无关。**关档逐字节不变**（`6859ec53…` 对 HEAD 树同口径）。`paging_gate.py` 新增 W pin（3 条变异自检 + 真编 ASID 档 + PAGES=0 必须被 `#error` 拒） | **仍缺**：TLB shootdown（改自己的映射仍按 VA 失效，多核要 IPI，SMP 侧未到）；真实硬件未验证（QEMU 语义）；`invtlb` 的 ASID 语义已由 U-7b 取证（op3 按 VA、不看 ASID；op6 是整表清空而非定向），本载体上没有可用的按 ASID 定向失效，读回校验继续保留 | QEMU LA64 实跑，见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.28 |
| U-8 | 退出码通道 | **已做完并验证（2026-11-17，QEMU LA64 实跑）**：`THREAD_CTRL` 子 4 = `ARKRTOS_THREAD_SUB_EXIT_CODE`（`p[1]` 是 int32 码，负数原样），行为与子 3 相同、只多一个可读的码；用户侧 `arkrtos_thread_exit_code(int32)`，关档退化成 `arkrtos_thread_exit()`（调用点无需 `#if`）。码先落 TCB（`exit_code` + `exit_code_set`），再由装载器在「任务变 `INVALID` 的那一次观察」取走存进 `arkrtos_elf_info_t`（懒清理，退出路径不回调任何人）；`exit_code_set` 区分「以 0 结束」与「没上报」 | 开关 `ARKRTOS_USE_EXIT_CODE` 默认 0，仅 qemu_loongarch64 开 1；关档 RV32 镜像 235828/128/628228 逐字节不变，开档每 TCB +8 B。`wait <task id> [timeout ms]`（shell 侧轮询）与 `main` 返回值转码（`arkrtos_app_exit` 走 `arkrtos_thread_exit_code`）2026-11-17 已补上，F2 pin 与五条 QEMU 判据见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.20.7。小程序 SDK 与可下载模块的退出码转发也已同轮补上（`mini_sdk` 的 `arkrtos_mini_exit`、`modld` 的 `mod_task_tramp`，读数 `ld modhello.o alpha 42` + `wait 4` ⇒ `exit code 3`），门禁加 F2b pin。**仍没做**：driver_sdk（取舍：无观察者）、RV32 开档读数、ARM 上板 | **已收**（细节见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.20；门禁 = `tools/elf_gate.py` 的 F pin） |
| U-9 | `fork` / 真正的 `exec` 替换自身 | **`execve` 已做（2026-11-21，QEMU LA64 实跑）**：同任务换镜像——`elf_load()` 多一个 `start_task` 开关（为 0 时只把段铺进调用者自己的空间、交回入口 / `sp` / `tp`，一个任务不起），port 的 `arkrtos_port_svc_exec_frame()` 把这三个值写回**当前 trap 帧**并补 `dbar 0`+`ibar 0`（就地覆盖同一段 VA，真机不做 icache 同步就是跑旧程序半截）。能就地覆盖的根据：`elf_check_range()` 把段限制在 `stack_bottom` 以下，而活栈 / trap 帧 / 内核 C 栈都在 `[stack_bottom, argv_start)`。读数：stage1→stage2 同 pid（11）、`.data` 标记回到文件初值、fd 3 仍读出 ELF 魔数、`brk(0)` 回到基点、`exit code 42`；反假绿（把写帧函数改成「校验完直接返回」）读数立刻变 `execve returned …` + `exit code 1`。**`fork` / `clone` + `wait4` 已做（2026-11-23，QEMU LA64 实跑，`ARKRTOS_USE_LINUX_FORK` 默认关）**：`arkrtos_paging_space_clone()` 逐 8 KB 对复制父空间、`clone_frame()` 复制父的 trap 帧并把 `a0` 清 0，子进程从 `clone` 返回处读到 0、父读到子任务号；`wait4` 只认 `options 0/WNOHANG`，无 `WNOHANG` 时**真阻塞**（可重启系统调用：睡下、`ERA` 退回 `syscall`、唤醒后重放）、退出码没上报回 `-EIO`、reap 后记账清零（同号新实例靠 `generation` 认出来）。读数：`[fork]` **47 条** check 全 `ok`（含阻塞 `wait4` 真等了 >= 40 ms、父读端在子关掉自己那份后仍读到 3 字节、跨任务 `SIGCHLD` 真调到）+ `child pid != parent` + `exit code 0`；修复过程中抓到一个真缺陷——父子共享 VA 时不能用「帧地址相等」判断「没切」（见 [Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.md) §8） | `fork` 需要地址空间复制，与「一个任务一块静态窗口」不是同一级工作量；`fork` 已有：fork 档每进程 fd 表（`clone` 复制、管道引用计数 +1）、跨任务信号、阻塞 `wait4` 都已在 QEMU 上有读数，**写时复制已做（2026-11-23，`ARKRTOS_USE_PAGING_COW` 默认关，QEMU LA64 实跑 52 条 check）**：`space_clone()` 一个字节都不搬，只把父的每 8 KB 对指给子（引用计数 1→2 + 父条目降只读），第一次写命中只读条目才复制；**栈页强制私有**——trap 帧压在 App 自己的栈上（`eentry` 第一条指令就 `sp -= 256`），栈页留只读会让 PLV0 压帧变成嵌套 PME（实测停机）；仍是「2 个地址空间 × 2 MB 受帧池约束」，没有 swap 时的 COW 只是延迟复制。**`MAP_SHARED` 匿名共享页也已做（2026-11-23，`ARKRTOS_USE_PAGING_SHM` 默认关、必须叠在 COW 档上，QEMU LA64 实跑 60 条 check 里的 8 条：mmap 时刻建页清零、fork 只挂引用、父子互相看得见对方的写）**，见 [Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.md) §8.3；线程已做（`CLONE_THREAD`，U-25，§8.10）；`execveat` / `FEAT_EXECFD` 无；其它 port（RV32 / Cortex-M / LA32）走弱定义回 `-ENOSYS` | M3（部分：execve / fork+wait4 / fd 继承 / 跨任务信号 / COW 已收，线程随 U-25 已收） |
| U-10 | 动态链接（`PT_INTERP`、`ld.so`） | **已做（2026-11-20，QEMU LA64 实跑）**：打开 `ARKRTOS_USE_DYNLOAD` 后内核按 Linux 约定装载解释器（主程序 `ET_EXEC`/`ET_DYN` 都收）、铺 9 项 auxv、入口跳解释器；配套自研 `ld-ark.so`（`ET_EXEC` 固定 `0x02100000`，支持 `R_LARCH_RELATIVE`/`R_LARCH_64`/`JUMP_SLOT`/`TLS_TPREL64`，以及「静态 TLS 块 + initial-exec」）。读数：`dynmain` 两种 `e_type` 各 2 次 `PASS` + `exit 105`；坏夹具（`PT_DYNAMIC` 里留未解析符号）`exit 127`。默认档仍是 `ERR_FORMAT`，且检测顺序提前到扫 `PT_LOAD` 之前（同一错误码）。**仍不支持**现成发行版二进制：`PT_INTERP` 指向 glibc 的 `ld-linux-loongarch-lp64d.so.1`，仓里没有；glibc 还要 `rseq`/TLS/文件映射，以及 futex 的其余 op（本内核已有 WAIT/WAKE 最小一档，默认关） | 只覆盖「自研装载器 + 一级依赖 + 立即重定位」：无懒绑定、无 `.init_array`、`mprotect` 在 `ARKRTOS_USE_PAGING_MPROTECT` 档有页级写保护（4 KB 粒度，见 [Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.md) §8.6）、关档只记账（整窗 RWX）、`ld.so` 自身不签名、`libc` 兼容面只有 6 个号 | M3（部分） |
| U-11 | 文件描述符继承 / 管道 / 信号 | **管道已做（2026-11-21 起，2026-11-27 U-26 改为默认阻塞，QEMU LA64 实跑）**：`pipe2`（59）环形缓冲 + 两端引用计数，`read`/`write`/`close` 全分派，跨 `execve` 存活；**默认阻塞 + `O_NONBLOCK` 档**（U-26）：空读挂起等到有字节或写端全关（回 0），写满挂起等到读端排空，读端全关还写回 `-EPIPE` + SIGPIPE；阻塞走「登记 + 100 ms 时间片重放」（`arkrtos_port_svc_restart()`），`O_NONBLOCK` 档才是短读 / `-EAGAIN`。`O_CLOEXEC` 自 2026-11-27 起被接受、exec 换帧后还槽。读数 30 条 check 全 ok + `exit code 55`，两处反假绿变异已复验并还原；跨执行流（父写子读、子写父读、写端全关回 EOF）另 20 条在 fork 档。**信号已做最小一档（2026-11-21，QEMU LA64 实跑）**：`rt_sigaction`/`rt_sigprocmask`/`kill`/`tkill`/`tgkill`/`rt_sigreturn` 六个号，同一任务自我投递、在系统调用返回前投递，信号帧 = 32 B 头 + 整份 trap 帧快照（含浮点寄存器区，LSX 档连向量区一起）；31 条 check 全 ok + `exit code 138`，四处反假绿变异已复验并还原（含 LSX 档的两处向量区变异）。**fd 继承已做**（fork 档每进程 fd 表：`clone` 复制整表、管道两端引用计数各 +1，子关只减自己那份） | 管道默认阻塞（U-26），与 Linux 一致；`O_NONBLOCK` 档才是短读 / `-EAGAIN`（缓冲 256 B、最多 2 条、fd 槽 8）；信号已有跨任务投递（按 pid 定位 + 唤醒），仍无抢占式投递、无实时信号、无 `siginfo` | M3（部分：pipe2 / 信号 / fd 继承已收） |
| U-12 | 软定时器栈的 32 位侧复核 | **已测并已改（2026-11-17，QEMU RV32 实跑）**：96 字 = 384 B 在同口径下用掉 **372 B（fill 扫描，96%）**，只剩 12 B；RV32 陷阱帧 128 B ⇒ 任何一次中断正好切到它就踩出去。已把 RV32 板级（`board/qemu_riscv32/arkrtos_board_config.h`）的 `ARKRTOS_TIMER_TASK_STACK_WORDS` 由默认 96 改为 256（1 KB，与 `board/qemu_loongarch32` 同值），改后同口径读数 **372/1024 = 36%**，`utest` 13/13 不变、镜像 text 不变（只动 `.bss`）。**顺带纠一条读法**：旧读数「峰值 184 B、剩 200 B」是 psp 单路（47%），fill 扫描才是 372 —— 只读 psp 会把 12 B 余量读成 200 B | 与 LA64 同型的风险，此前只是没测 | **已收（RV32 已改；LA32 2026-12-04 实测 320 B / 1024 B = 31%，板级本就是 256 字，无需改）；STM32 仍欠** |
| U-14 | 控制台任务栈的 32 位侧复核 | **RV32 已测（2026-11-17），但 LA64 那个用例在 RV32 上不存在**：RV32 shell 的 `help` 里没有 `ld` / `modules` / `lkup`（`modld` 在 32 位档被 64 位守卫拒绝）⇒ LA64 那个「3 KB 被 `ld` 用到 100%」的场景在 RV32 上无法复现。只能给「已跑命令集」的读数：3 KB 栈跑 `help` + `fs ls /` 峰值 2120 B（69%），跑 `utest run` + `sec all` + `audit` + `dmesg` 峰值 2172 B（70%），距 90% 门限有余量。**这不是「3 KB 在 RV32 上够用」的证明**，只是「已跑过的这些命令不越界」 | STM32 侧仍没测（需上板）；LA32 已于 2026-12-04 用自建 `qemu-system-loongarch32` 取到读数——3 KB 栈跑整条命令链峰值 2320 B = 75%，+128 B 帧后仍剩 624 B，判据成立但压在 75% 提醒线上；RV32 侧剩下的风险是「还没跑到的命令」而不是「`ld`」 | **RV32 与 LA32 已取读数（限定为已测命令集，2026-11-17 / 2026-12-04）；STM32 仍欠** |
| U-15 | 撤销 / 回收映射（unmap） | **已做完（2026-11-17，QEMU LA64 实跑）**：`arkrtos_paging_unmap_span(va, size)` + port `arkrtos_port_paging_unalias(va)`，拒绝码 -1 未对齐 / -2 静态跨度 / -4 没登记过；槽位只在 8 KB 对两半都空时回收，`arkrtos_paging_dyn_used()` 给占用量。**实测推翻原设计**：只重写 MTLB 不够（STLB 与 QEMU softmmu 留着旧翻译 ⇒ `look` 报 no entry 却仍读到旧页），修法是先 `invtlb` 两半再 `tlbwr` | 动态映射现在可撤销、槽位可回收；`pmap test` 串成 map/unmap/rebind/unmap；撤销后访问该 VA 触发 refill（负向证据）；`flush()` 整表 flush 仍空操作 | **已收**（细节见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.18） |
| U-13 | 栈溢出 / 陷阱帧越界的检测 | **已做完（2026-11-17）**：开关 `ARKRTOS_USE_STACK_GUARD`（默认 n），判据是读 `stack_bottom[0]` 是否仍为 `0xed01`（不是比 PSP，陷阱帧/野指针改栈底而 PSP 仍在上方），落点在调度切换与 LA64/RV32 的 C trap 入口 | 命中记 `ARKRTOS_FAULT_STACKOVF` + `[STK] task N` + 摘任务；QEMU 实跑与门禁见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.15 | 已收 |
| U-17 | PT_TLS（静态线程指针） | **静态通路已做（2026-11-20，QEMU LA64 实跑）**：开关 `ARKRTOS_USE_ELF_TLS`（缺省 0，`depends on ARKRTOS_USE_ELF`；非 LoongArch 端口开档是编译期 `#error`）。`elf_measure_image()` 读 `p_type=7` 并校验（`filesz<=memsz`、对齐、第二个 `PT_TLS` 拒绝），`tls_va = bias+p_vaddr` 记进 `elf_image_t`，窗口上限 `hi` 推到 TLS 末尾（`.tbss` 常在最后一个 `PT_LOAD` 之外）；`elf_write_tls()` 搬 `filesz` 字节再清 `memsz-filesz`；`elf_start_task()` 多一个 `tp`，降权后 `arkrtos_port_task_set_tp()` 写 `frame[LA_FR_TP]`（帧偏移 8 B = `$r2`，`.S` 恢复路径本来就有 `ld.d $tp`）。约定取自实测：两份独立工具链编同一份夹具，反汇编都是 `add.d $r12,$r12,$r2`，TPREL 偏移 0/4 ⇒ **TP = p_vaddr + bias** | **仍缺**：TCB 布局（`tcbhead_t`/`dtv`/自指指针）、`set_tid_address` 语义、通用动态 TLS（`DTPMOD`/`DTPREL`）与库内 local-exec 立即数修补；只有 LA64 有 set-tp 原语。**内核装载器不做 `R_LARCH_TLS_TPREL64`（真实样本 17 条）**——这一档由自研 `ld.so` 在用户态处理（2026-11-20，提交 `966e7df`，见 [动态链接与PT_INTERP](动态链接与PT_INTERP.md) §3 第 7 步），别读成「TPREL64 全链不支持」 | 已收静态部分（QEMU LA64 实跑，见 §10；门禁 = `tools/elf_gate.py` H1/H2/H3） |
| U-18 | 装载器地址宽度 / 宽 VA 窗口 | **已做（2026-11-20，QEMU LA64 实跑）**：全链地址都是 `unsigned long`（判据不再有 `p_vaddr > 0xFFFFFFFF`、`elf_build_stack()` 的栈对齐掩码、port 两处取 ERA 指令的 `pc`）；窗口 VA 与物理帧解耦，`WIN_VA=` 构建开关把窗口基址、内核链接基址与夹具基址一起抬。读数：`WIN_VA=0x120000000` 档 `linux_hello`（Linux ABI，指针走 64 位寄存器）`[linux] PASS` + `brk(+4096) -> 4832890880` + `exit code 7`，`[MOD]` / `[FS]` 全 PASS，无 fatal | native SVC 参数块**已补**（2026-11-21，QEMU LA64 实跑）：开关 `ARKRTOS_USE_WIDE_SVC_ARGS`（默认 0）把参数块槽升级为 `unsigned long`，子命令号在 `p[0]` 高位置 `ARKRTOS_SVC_SUB_WORD`（`0x80000000UL`）标记，内核 30 个 `svc_*()` 用 `SVC_WIDE_GUARD()` 校验「块在用户 RAM 且标记置位」；宽档读数 `[hello] entry sp=4833918976`（= `0x1201FC000`，> 4 GB）下 hello 正常打印 4 行并由 `exit code = argc` 退出，默认档 31 条信号判据与 8 个 `PASS` 不变；两向混用都失败（宽内核 + 窄 App 打一次性日志 `wide-args kernel got a 32-bit param block; ...` 并拒绝）。**仍缺**：每进程独立 VA 空间（现在仍是单一窗口）与运行期建页表；`kernelsrc/sdk/mini_sdk/arkc/` 仍是 `u32` 基（宽 VA 下不在该机制范围内）；SVC 返回寄存器只有 32 位，宽档下 mempool 块地址高于 4 GB 时返回 0 而不是截断地址 | 已收地址宽度（QEMU LA64 实跑，见 §11；门禁 = `tools/elf_gate.py` / `tools/ci_gate.py`） |
| U-19 | LoongArch LSX 向量寄存器（`$vr0..$vr31`） | **已做（2026-11-21，QEMU LA64 实跑）**：开关 `ARKRTOS_USE_LSX`（缺省 0，依赖 `ARKRTOS_USE_FPU=1`，不满足是编译期 `#error`）。帧在 FPR 区之后追加 512 字节向量区（`528 + 16*i` 放 `$vr{i}`，帧长 **528 -> 1040**，`si12` 偏移上限 2047 内），`LA_FP_SAVE/RESTORE` 各多 32 条 `vst`/`vld`，`start.S` 置 `EUEN.SXE`（bit1）；C 侧只改 `LA_FR_SIZE`/`LA_FR_WORDS`，`arkrtos_port_swap_frame_bytes()` 是 `return LA_FR_SIZE` ⇒ 栈预算检查自动跟随。自检（`example/qemu_loongarch64/main.c` 的 `[lsx]` 块）：两个任务各持一份 32 x 16 B 图案，每轮 `vld` 全量装 -> 必被切走 -> `vst` 存回 -> 逐字比对，50 轮。读数 `[lsx] pre bad=0`（前置对照：装完立刻存、不经切换）+ `[lsx] A bad=0 rounds=50 \| B bad=0 rounds=50 -> PASS (vr0..vr31 per task across switches)`；反假绿（两处 `#if` 改 `#if 0`）立刻变 `A bad=50` / `B bad=49` FAIL 而 `pre` 仍 `bad=0`，已还原。默认档逐字节不变（`3e6858e8…`） | **仍缺**：LASX（`$xr0..$xr31`）——`EUEN.ASXE` 故意保持 0，`xvst` 要 32 字节对齐而帧基址只保证 16 字节，用到落 `Ecode=13 INE` 显式故障；每任务栈 +512 B 由使用者按余量判断；只有 LA64 port 消费这个宏 | 已收（QEMU LA64 实跑，见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.31；门禁 = `tools/lsx_gate.py` 6 项） |

---

## 7 复现步骤

```bash
cd "/d/工作/git_project/ark rtos"

# 1) 构建 LA64（Makefile 会把 hello.c 编成 ELF64 再转成 C 数组编进镜像）
make -f example/qemu_loongarch64/Makefile -j8
ls -l build/qemu_loongarch64/ark_qemu_la64.elf

# 2) 跑 QEMU，用管道喂命令（QEMU 没有宿主文件注入通道，
#    hello.elf 是靠 elf_blob.py 变成数组编进镜像、由演示任务写进 ramfs 的）
python - <<'PY'
import subprocess, time
qemu = r"D:/env/tools/qemu/qemu9/mingw64/bin/qemu-system-loongarch64.exe"
p = subprocess.Popen([qemu, "-machine", "virt", "-kernel",
                      "build/qemu_loongarch64/ark_qemu_la64.elf", "-nographic"],
                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
time.sleep(9)
for c in ["exec /mnt/ram/hello one two\n",
          "exec /mnt/ram/hello a0 b\n",
          "exec /mnt/ram/hello a1 b\n",
          "/mnt/ram/hello direct\n",
          "hwsafe\n"]:
    p.stdin.write(c); p.stdin.flush(); time.sleep(2.5)
p.stdin.write("\x01x"); p.stdin.flush()
print(p.communicate(timeout=10)[0])
PY

# 3) 判据（缺一不可）
#    - 每个 exec 都有 [hello] ... bye，且 [ELF] ... finished
#    - 全程没有 "[LA64U] KERNEL refill" / "FATAL"
#    - 最后 hwsafe 报 "devs=0 owners=N"，dev_n 不是天文数字
```

装载器门禁与整体门禁：

```bash
python tools/elf_gate.py      # 默认档零变化 / LA64 正向编得过 / 机器码/类型/窗口缺失都要被拒
python tools/ci_gate.py       # 以末行为准（目前 47 项），含 paging / elf / modld / payload-sign / stack-guard 五组
```

---

## 8 写一个能跑的程序（最小清单）

1. 链到窗口基址：`-Ttext=0x02000000 -e _start -Wl,-z,max-page-size=4096 --strip-all`；
2. `_start` 用汇编垫片把 `sp` 传进 C（§3.1），别让编译器序言先动 `sp`；
3. 用 `uint32` 参数块调 SVC（§3.2），指针截断到 32 位；
4. 退出用 `ARKRTOS_SVC_THREAD_CTRL` 的 `EXIT`（无 code）；
5. 程序里**不要**假设自己是 PLV0：它在 PLV3，碰窗口外的地址会立刻被 TLB 拦住。

`example/qemu_loongarch64/elf/hello.c` 是一份可编译的模板（含 `elf_blob.py` 打包步骤）。

---

## 9 RV32（无 MMU）上的 ELF32：U-4（2026-11-17，QEMU 实跑）

### 9.1 为什么无 MMU 也能跑 ELF

「跑 ELF」需要的是**地址在装载期可定 + 程序拿不到内核地址**，这两条 PMP 也能给：
板级划出一块 1 MB 的可执行 RAM 窗口（`0x80A00000`，1 MB 对齐——PMP 区域必须是
2 的幂且按自身对齐），装载器把 `PT_LOAD` 段写进去、把任务的两个窗口都指到它，
再把 `is_priv` 置 0。于是 U 模式任务看得见的只有这一块，其余地址一碰就是
`mcause=5/1` 的访问异常。**它没有地址空间隔离（所有实例共用同一块窗口），
有的是「窗口隔离」**——别把这份读数说成「RV32 也有进程模型」。

### 9.2 32/64 位共用一份装载器

`arkrtos_elf.c` 里所有字段读写都走 `elf_word_t`，宽度与偏移由
`__SIZEOF_LONG__` 选出的宏表决定：

| 常量 | 64 位（LA64） | 32 位（RV32） |
|---|---|---|
| `ELF_EHDR_SIZE` / `ELF_PHDR_SIZE` | 64 / 56 | **52 / 32** |
| `ELF_EH_PHOFF` / `_PHENTSIZE` / `_PHNUM` | 32 / 54 / 56 | **28 / 42 / 44** |
| `ELF_PH_OFFSET` / `_VADDR` / `_FILESZ` / `_MEMSZ` | 8 / 16 / 32 / 40 | **4 / 8 / 16 / 20** |
| 期望 class / 机器号 | `ELFCLASS64` / 258（LOONGARCH） | **`ELFCLASS32` / 243（RISCV）** |

class 与本 port 宽度不匹配时直接 `ERR_FORMAT`（64 位 port 装 ELF32 会按 8 字节
读栈上的 `argc/argv`，那是静默错答案）。`tools/elf_gate.py` 的 G pin 把这 11 个
偏移逐个钉住。

### 9.3 三个只在 RV32 上出现的坑

1. **`-Ttext` 会把第一个 LOAD 段回退一页**：以 `0x80A00000` 链接，`readelf` 里
   LOAD 却是 `0x809FF000`，装载器随即报「段在可执行窗口外」——看起来像装载器
   bug，实际是链接基址少了一页。改用 **`-Wl,-Ttext-segment=0x80A00000`** 后 LOAD
   与 `.text` 同在 `0x80a00000`。Makefile 里 `ELF_WIN` 与板级
   `ARKRTOS_ELF_WINDOW_BASE` 必须同值，G pin 对账。
2. **示例程序的退出码子命令可能没编进去**：`ARKRTOS_THREAD_SUB_EXIT_CODE`（子 4）
   在 `#if (ARKRTOS_USE_EXIT_CODE == 1)` 里，RV32 默认档是 0 ⇒ 子 4 走 `default`
   返回 -1，程序掉进 `for(;;)`；**ELF 任务优先级不低于 shell ⇒ shell 永远拿不回
   CPU**（现象：`exec` 之后一条 shell 输出都没有，连「finished」都不打，
   `arkrtos_elf_exec_space()` 停在返回前）。修法：示例程序在子 4 之后再发一次
   **子 3 `ARKRTOS_THREAD_SUB_EXIT`** 兜底——子 3 是 ABI 里始终存在的那条。
3. **装配期竞态**：`arkrtos_task_register()` 内部就把任务挂进就绪集，而「降权」与
   「MPU 窗口写回」是它之后的两步。中途被 tick 切走时，任务以半配置状态起跑：
   还在 M 模式则照跑，已降权但窗口没写回则 `mcause=1 mtval=0x02000000 from=M`
   ——表现为**间歇性失败**（5 连跑 2 败）。修法：把 注册 → 降权 → MPU 写回
   整段包进 `ARKRTOS_ENTER_CRITICAL()/ARKRTOS_EXIT_CRITICAL()`。

### 9.4 读数（5 连跑，全部一致）

```
mark@arkrtos:~$ exec /mnt/ram/hello32 a b c
[hello32] entry sp=-2135965696 argc=4          # = 0x80AFC000，窗口顶
[hello32] hello from an ELF32 program
[hello32] argc=4
[hello32] argv[0]=/mnt/ram/hello32   argv[1]=a   argv[2]=b   argv[3]=c
[hello32] bye, exit code = argc
TASK:4717 task 8 exits (self kill)
[ELF] /mnt/ram/hello32: 1081 B, 2 segment(s), entry 0x80A00074, sp 0x80AFC000, argc 4, task 8, space 0
[ELF] /mnt/ram/hello32: finished after 0 ms (space 0)
```

同一份日志里另有**预期**负对照：`mcause=5 mtval=0x02000000 from=U task=3`（U 模式
读 CLINT 被 PMP 拦住）与 `mcause=2 mtval=0x30046073`（U 模式写 mstatus 被拒）——
隔离仍在，不是"跑起来就把保护关了"。

### 9.5 默认档零变化

`ARKRTOS_USE_ELF=0` 时：`arkrtos_elf.c` 编成空目标；板级给 MPU 的
`ARKRTOS_MPU_ELF_WINDOW_*` 两个别名被 `#if defined(ARKRTOS_USE_ELF) && (…==1)`
挡住（不挡的话 `mpu.c` 的窗口分支会编进默认镜像，实测体积 +564 B）；
`arkrtos_mpu_code_in_ram()` 在无窗口宏时保留改动前的三元表达式写法（改成等价的
if/return 也会掉 16 B，验证时会当成真差异）；
Makefile 的 `hello32` blob 依赖是 `$(if $(findstring ARKRTOS_USE_ELF=1,…),…)`
的条件依赖。判据：与同一 `SOURCE_DATE_EPOCH` 下的 HEAD 构建
`objcopy --strip-debug` 后 **sha256 逐字节相同**（本次实测
`7cf766ae…10b92a4`，text/data/bss = 235828/128/628228）。

### 9.6 已知限制

* 所有 RV32 实例共用一块窗口 ⇒ 不并发、不隔离实例之间（U-4 只做「跑得起来」）。
* PMP 区域只有 8 条左右且当场景是 2 条（RX/RW）；窗口不能给单个任务再加细分。
* 故障诊断：ELF 任务的陷阱帧在 `0x80A…` 窗口里，`arkrtos_port_fault_detail()`
  的 `[FRAME]` 打印范围仍是内核 RAM（`0x801…`），ELF 任务出陷阱时只打
  `mcause/mepc/ra`，不打 GPR。为了不让默认档字节变化，这条**没有**改。

---

## 10 PT_TLS：静态线程指针（U-17，2026-11-20，QEMU 实跑）

### 10.1 做了什么

开关 `ARKRTOS_USE_ELF_TLS`（默认 0）。打开后三处改动：

1. **测量**：`elf_measure_image()` 扫段表时认 `p_type == 7`（`ELF_PT_TLS`），校验
   `filesz <= memsz`、`p_align` 是 0/1/2 的幂且 `bias+p_vaddr` 真对齐、只允许一个
   `PT_TLS`；把 `tls_va = bias + p_vaddr` 与大小记进 `elf_image_t`，并把窗口上限
   `hi` 推到 `tls_va + memsz`——**`.tbss` 常常落在最后一个 `PT_LOAD` 之外**，
   不推这一下就会漏掉一段该清零的内存。
2. **铺段**：`elf_write_tls()` 在普通段搬完之后把 `filesz` 字节从文件搬到 `tls_va`
   （分页档经 4 KB 暂存窗口，非分页档直接读），再把 `memsz - filesz` 清零。
3. **写 TP**：`elf_start_task()` 多一个 `tp` 参数，在**降权之后**调
   `arkrtos_port_task_set_tp(stack_ptr, tp)`；LA64 实现是 `frame[LA_FR_TP] = tp`
   （`LA_FR_TP = 1`，帧偏移 8 字节 = `$r2`）。`arkrtos_context.S` 的恢复路径本来就有
   `st.d $tp, $sp, 8` / `ld.d $tp, $s0, 8`，所以汇编一行没动。

非 LA64 端口开这个档是**编译期 `#error`**，不做空操作（RV32 已实测命中那条错误）：
`arkrtos_port_stack_init()` 造的帧所有槽都是 0，没有 set-tp 原语就会得到
「TP=0 但自称支持 TLS」的错答案。

### 10.2 约定：TP = PT_TLS.p_vaddr + bias

不猜 psABI，而是用两份**互相独立**的工具链（本仓 newlib 交叉 gcc、龙芯 8.3 glibc
`loongarch64-linux-gnu-gcc`）各编同一份「两变量 TLS」夹具，反汇编读出来：

```
lu12i.w / ori / lu32i.d / lu52i.d   ; 拼出 TLS 变量的绝对地址
add.d   $r12, $r12, $r2             ; 加上线程指针
```

偏移是 **0**（`.tdata` 变量）与 **4**（`.tbss` 变量），即 **TP 指向 TLS 块首**、
TPREL 非负。这就是静态 local-exec 的形态。

**写死的边界**：这不是 glibc 的 TCB 布局（`tcbhead_t`、`dtv`、自指指针、静态 TLS
的模块偏移都在 glibc 那边定义）。「TP 指向一块 TLS」与「glibc 能起来」是两件事。

### 10.3 读数

夹具 `example/qemu_loongarch64/elf/tls_main.c`（5008 B，带签名 tag）退出码即判据：
**9** = `.tdata` 模板/TP 不对，**10** = `.tbss` 没清零，**11** = `write` 返回值不对，
**3** = 两格都过。

```
[tls] write /mnt/ram/tls_main rc=0 size=5008
[tls] exec rc=0
TLSOK
[tls] finished after 0 ms, exit code 3
```

**夹具必须带 `volatile`**：第一版两个 `__thread` 变量没写 `volatile`，`-O1` 把 TLS
访问折成常量，链接产物**连 `PT_TLS` 都不剩**——那是「测了但什么也没测」的假夹具。

### 10.4 默认档零变化

| 口径 | 默认档（`ARKRTOS_USE_ELF_TLS=0`） | 开档 |
| --- | --- | --- |
| 镜像 text/data/bss | `414896 / 448 / 5112340` | `420944 / 448 / 5112340`（+6048 B） |
| `arkrtos_elf.o` | `5003 / 4 / 4248` | `5531 / 4 / 4248`（+528） |
| `arkrtos_port.o` | `11872 / 4 / 1157` | `11920 / 4 / 1157`（+48） |
| `elf_demo.o` | `22278 / 0 / 4096` | `27830 / 0 / 4096`（+5552，含 5008 B 夹具 blob） |

默认档体积已由 414208 变成 **414896（+688 B）**：多出来的是 64 位地址运算（§11）与宽 VA 诊断，行为经 QEMU 读数一致。关档时 PT_TLS 仍然一个字节都不读——`arkrtos_elf.o` 的 text 反而少了 16 B，因为栈对齐掩码从 32 位常量换成了 `~0x7UL`。

### 10.5 门禁

`tools/elf_gate.py` 新增 H 段：

* **H1** LA64 开 `-DARKRTOS_USE_ELF_TLS=1`，`arkrtos_elf.c` 与 la64 port 两个 TU
  必须编得过；
* **H2** RV32 开 `-DARKRTOS_USE_ELF=1 -DARKRTOS_USE_ELF_TLS=1` 必须**编不过**，
  且错误文本点名 `ARKRTOS_USE_ELF_TLS`；
* **H3** 接线 pin：`ELF_PT_TLS (7u)`、`tls_va`、`elf_write_tls(`、`tls_memsz`、
  `arkrtos_port_task_set_tp(` 与 `frame[LA_FR_TP] = tp;` 六处都在，并配一次变异
  自检（把写帧改成写 0，pin 必须报错）。

---

## 11 地址宽度与宽 VA 窗口（2026-11-20，QEMU 实跑）

真实发行版二进制链在 `0x120000000`，第一道拦路的是**地址宽度**：装载器的判据、
窗口切分、`elf_build_stack()` 与 port 的 TLB 入口原来都按 32 位算。

### 11.1 做了什么

* 全链地址改成 `unsigned long`：`elf_measure_image()` 不再有 `p_vaddr > 0xFFFFFFFF`
  这一条判据，`elf_build_stack()` 的栈对齐与 port 两个 `*_syscall_num()` 取指令的
  `pc` 都是 64 位。
* 窗口 VA 与物理帧解耦：窗口基址就取 `ARKRTOS_ELF_WINDOW_BASE`，构建时
  `WIN_VA=0x120000000` 把它和内核/夹具的链接基址一起抬上去（不传则逐字节不变，
  `make` 不跟踪 `WIN_VA` ⇒ 切档必须先 `clean`）。
* 诊断：`arkrtos_board_puthex()` 只吃 `uint32`，所以 fatal 行后面补一行全宽
  `[LA64U] full badv=… / full era=…`，且只在高 32 位非 0 时打 ⇒ 默认档输出不变。

### 11.2 两处真的踩到的 32 位截断

1. `elf_build_stack()` 的 `str_low &= ~0x7u;`：`~0x7u` 是 **uint32** 常量，提升到
   `unsigned long` 后高 32 位是 0，`&` 一下就把地址截成 `0x0201FFFF8`（反汇编证据是
   `lu32i.d $r14,0` 之后的 `and`）。改成 `~0x7UL`；`arkrtos_cfg.c` 里
   `arkrtos_task_stack_init()` 的 `stack_top` 是同一处同型。
2. `arkrtos_port_syscall_num()` / `arkrtos_port_linux_syscall_num()` 里的
   `uint32 pc = frame[LA_FR_ERA];`：ERA 是 `0x120000218`，截成 `0x20000218` 后
   `*(volatile uint32 *)(pc - 4)` 直接 `KERNEL refill` fatal。改成 `unsigned long`。

### 11.3 读数（`WIN_VA=0x120000000` 档）

```
[linux] PASS: every syscall answered as specified
[linux] brk(+4096) -> 4832890880
[linux] finished after 0 ms, exit code 7
[MOD] tamper check PASS
[FS] PASS
```

即 **Linux ABI 路径（指针走 64 位寄存器）在宽窗口下真能跑**，无 fatal。
native `hello` 在宽 VA 档下**没有输出**：它的 `DEV_IO` 参数块是 `uint32[]`，指针被
截断后内核 `arkrtos_kernel_user_ro_ok()` 拒绝。这条路现在会打一次显式诊断
（`SVC:… dev_io open: user pointer rejected (32-bit param block; wide-VA app must use
the Linux ABI for pointers)`），不再静默。

### 11.4 门禁与体积

`tools/elf_gate.py` 的 pin 与 `tools/ci_gate.py` 的 `elf` / `linux-abi` / `realbin`
三处覆盖编译与夹具形状。默认档镜像 `414896 / 448 / 5112340`（比原基线多 688 B：
64 位地址运算与宽 VA 诊断），TLS 开档 `420944 / 448 / 5112340`（见 §10.4）。

---

## 12 这一道的边界（不许读成更多）

1. **不是「发行版二进制能跑」**：地址宽度已经不是拦路的那一道（见 §11，宽窗口档
   QEMU 实跑通过），但**每进程独立 VA 空间与运行期建页表**仍没做，且 native SVC 的
   参数块是 `uint32[]`——宽 VA 下 App 不能经 `DEV_IO`/`DRV_MGR` 传 64 位指针。
2. **没有 TCB**、**内核装载器没有 `R_LARCH_TLS_TPREL64` 重定位**（内核 `elf.c` 只搬 `PT_TLS`；
   动态档的 TPREL64 由自研 `ld.so` 在用户态处理，见 [动态链接与PT_INTERP](动态链接与PT_INTERP.md)）、
   **没有 `set_tid_address`**、**没有通用动态 TLS**（`DTPMOD`/`DTPREL`）。这一道只覆盖静态 local-exec。
3. 宽 VA 档的读数来自 `qemu-system-loongarch64`，**不是真机**；两处 32 位截断是靠
   QEMU 上的 fatal 地址反查出来的，换端口要重新做一遍同类检查。
