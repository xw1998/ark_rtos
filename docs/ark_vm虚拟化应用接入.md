# ark_vm 虚拟化应用（RV32I 解释器）接入

**[简体中文](ark_vm虚拟化应用接入.md) | English([ark_vm虚拟化应用接入.en.md](ark_vm虚拟化应用接入.en.md))**

本文记录 **M2 起、到 M4b**（`vm run --linux`）的接线过程：把
[ark_vm](https://gitee.com/xw19981010/ark_vm) 这个 RV32I 应用级虚拟机接进 Ark RTOS，
形成第五种应用形态——**虚拟化应用**。

一句话：**应用二进制只编一份（`.arkvm`），换个架构不用重编**；代价是解释执行
（慢）。隔离是两层的：解释器做语义边界检查（越界只是 VM 自己 fault），
arena 又是静态数组、落在本任务的内存窗口里，打开 MPU/PMP 后由硬件再圈一层——
**崩溃不穿透内核**。

## 1. 与其它应用形态的关系

| 形态 | 二进制份数 | 隔离 | 谁能写 |
|---|---|---|---|
| 原生 App（`svcapp`） | 每架构一份 | MPU / PMP | 终端用户 |
| 小程序（mini） | 每架构一份 | 同 App | 轻量脚本式功能 |
| 原生 ELF（`exec`） | 每架构一份 | MMU / PMP 窗口 | 终端用户 |
| 可下载模块（`ld`） | 每架构一份 | 无（内核态） | 内核/驱动开发者 |
| **`.arkvm`（本文）** | **一份，跨架构** | 解释器语义层 + 宿主 MPU/PMP 窗口 | 终端用户 |

它**不取代**上面任何一种：`exec` 要的是性能，`ld` 要的是直接调内核 API，
`.arkvm` 要的是"同一份应用到处跑"。三者由各自的 Kconfig 开关选择，可以单开也可以同开。

## 2. 怎么开

`config/kconfig/Kconfig.features` 末尾新增 `menu "Application VM (ark_vm)"`：

| 符号 | 默认 | 含义 |
|---|---|---|
| `ARKRTOS_USE_ARKVM` | **n** | 总开关；`depends on ARKRTOS_USE_VFS`（VM 要从 VFS 读镜像） |
| `ARKRTOS_ARKVM_SHELL` | y | 注册 `vm` 命令。**故意不加 `depends`**：它只控制一条 shell 入口，与 VM 本体无耦合；带 `depends` 时依赖不满足会被 Kconfig 强制 n，命令直接消失（实现期踩过） |
| `ARKRTOS_ARKVM_ARENA_BYTES` | 20480 | 每实例线性 arena（最小 8192，最大 262144） |
| `ARKRTOS_ARKVM_STACK_BYTES` | 6144 | VM 任务自己的内核栈（不含 guest 栈，guest 栈在 arena 里；T109 起 3072→6144，LASX 帧 2080 B） |
| `ARKRTOS_ARKVM_IMAGE_MAX` | 24576 | 单个 `.arkvm` 文件大小上限（装载缓冲是静态的） |
| `ARKRTOS_ARKVM_TASK_PRIORITY` | 20 | VM 任务优先级（**数值大于** shell 的 14，即更低优先） |
| `ARKRTOS_ARKVM_MAX` | 1 | 并发实例数（1..4） |

改完 Kconfig 后重生成自动配置头：

```bash
python tools/kconfig/genconfig.py --defconfig config/arkrtos_defconfig \
       --out kernelsrc/include/arkrtos_autoconf.h
```

`kernelsrc/include/arkrtos_features.h` 里给了缺省值（`#ifndef ARKRTOS_USE_ARKVM → 0`），
所以没跑 genconfig 的老工程也不会编译失败。

## 3. 组件落点

| 文件 | 职责 |
|---|---|
| `kernelsrc/components/arkvm/arkvm_amalgam.{h,c}` | ark_vm core 的**合并单文件**（由该仓库 `tools/amalgamate.py` 生成），原样拷贝，不手改 |
| `kernelsrc/components/arkvm/arkrtos_arkvm.{h,c}` | 槽位管理、静态内存、`arkvm_port_t` 六个回调、VM 任务体、四条 shell 命令 |
| `kernelsrc/shell/arkrtos_shell.c` | 注册一条 `vm` 命令（`need` 估算同步 +1） |
| `example/qemu_riscv32/{Makefile,main.c}` | `USE_ARKVM=1` 开关、`.arkvm` → C 数组的 blob 规则、启动时把示例写进 ramfs |
| `example/qemu_riscv32/arkvm/hello.arkvm` | 示例容器（9 608 B），入库，构建不依赖 ark_vm 仓库在场 |
| `example/qemu_loongarch64/{Makefile,main.c}` | 同一个 `USE_ARKVM` 开关接到 LoongArch64 档；与 rv32 **共用同一份 `hello.arkvm`**（`.arkvm` 是跨架构的，这正是要证的东西） |

整个 `arkrtos_arkvm.c` 被 `#if (ARKRTOS_USE_ARKVM == 1)` 包住，关闭档是一个空 TU。

**为什么是 vendored 合并文件而不是 submodule**：两个仓库的提交不同步时，
submodule 会给出"core 明明改了、板上跑的还是上一版"这种最难查的故障。
合并产物跟着源码一起提交，ark_vm 侧 `tools/gate.py` 第 4 步
（`amalgamate.py --check --self-test`）负责防漂移：与源码不同步、或者合并产物
跑不过单测（含 41/41 指令覆盖），门禁直接红。

## 4. 端口映射（`arkvm_port_t`）

| guest 请求（`a7` 服务号） | 内核动作 |
|---|---|
| `0x00` EXIT | core 内部处理：任务体拿到退出码后清槽并自删 |
| `0x01` WRITE / `0x02` READ | core 内部处理（fd=1/2 走 `console_write`） |
| `0x03` SBRK / `0x04` CLOCK_US / `0x08` VMINFO | core 内部处理 |
| `0x05` SLEEP_US | `arkrtos_task_wait_internal((us + 999) / 1000)` |
| `0x06` YIELD | 开 `ARKRTOS_USE_LINUX_SCHED` 时 `arkrtos_task_yield_internal()`，否则空实现 |
| `0x07` LOG | `ARKRTOS_CONSOLE_PRINTF("[vm] %s: %s\n", tag, msg)` |
| 宿主段 `0x10..0x3F` | 一律 `ARKVM_ENOSYS`（M3 再逐项接：时间/随机/文件/网络） |
| fault 回调 | 打印 `[VM] pc=… inst=… fault=… addr=… insns=…`，随后杀任务 |

`console_write` 落在一个 160 B 的静态行缓冲里，按行调 `arkrtos_console_puts`，
避免 guest 每个字节都进一次内核日志路径。

## 5. 用法与实跑读数

```text
vm run [--linux] <path.arkvm> [args...]   起一个实例（当前上限 1 个）
vm list                                   列实例（状态 / 任务 id / 退出码）
vm kill [n|task id]                       杀实例（默认第 1 个）
vm stat                                   槽位与容量读数（含 abi=）
```

`--linux` 在**装载期**把 guest 人格换成 Linux 号表（asm-generic rv32，34 个号）；
不加就是 ark_vm 自己的私有 ABI，默认路径逐字节不变。选项只允许出现在路径之前，
用 `--` 收尾；路径之后是应用自己的参数，`-x` 不会被 shell 吃掉。

QEMU `qemu_riscv32`（virt, rv32imac）实跑，`USE_ARKVM=1`：

```text
[FS] ls /mnt/ram:
  hello.txt size=17
  hello size=9608
[ARKVM] write hello rc=0 bytes=9608
ark@arkrtos:~$ vm run /mnt/ram/hello
[VM] running /mnt/ram/hello as task 7, 9480 B image, 20480 B arena
hello, ark_vm
[VM] exit 0
TASK:4738 task 7 exits (self kill)
ark@arkrtos:~$ vm list
  no VM instance running (limit 1)
ark@arkrtos:~$ vm stat
vm stat: nothing running
```

三条负对照：

| 输入 | 读数 | 说明 |
|---|---|---|
| `vm run` | `usage: vm run <path.arkvm> [args...]` | 缺参不占槽 |
| `vm run /mnt/ram/nope` | `[VM] read: /mnt/ram/nope rc=-1` | VFS 读失败即返回，不注册任务 |
| `vm kill`（空态） | `vm kill: no such instance` | 空操作不误杀 |

正常退出后槽位释放（`vm list` / `vm stat` 回到空态），任务也自删，
没有留一个"僵尸 VM 任务"。

QEMU `qemu_loongarch64`（virt, lp64d）实跑，`USE_ARKVM=1`，镜像路径换成
`/mnt/ram/hello.arkvm`（原因见下）：

```text
[ARKVM] write hello rc=0 bytes=9608
ark@arkrtos:~$ vm list
  no VM instance running (limit 1)
ark@arkrtos:~$ vm run /mnt/ram/hello.arkvm
[VM] running /mnt/ram/hello.arkvm as task 11, 9480 B image, 20480 B arena
hello, ark_vm
[VM] exit 0
TASK:4739 task 11 exits (self kill)
ark@arkrtos:~$ vm list
  no VM instance running (limit 1)
ark@arkrtos:~$ vm stat
vm stat: nothing running
ark@arkrtos:~$ vm run
usage: vm run <path.arkvm> [args...]
```

M3 的系统服务演示（`svc_demo.arkvm`）不再靠手敲命令，改为开机自检，
读数与接线见 §10。

与 rv32 逐行比对：`[VM] running …` 的**任务 id（11 vs 7）与路径**因平台而异，
其余（`9480 B image, 20480 B arena`、`hello, ark_vm`、`[VM] exit 0`、
`TASK:<tick> task <id> exits (self kill)` 的形态、三条负对照原文）完全一致。
注意抓取日志里 `hello, ark_vm` 常与 shell 提示符出现在同一行
（`ark@arkrtos:~$ hello, ark_vm`）——那是交互式 tty 回显交错，不是输出差异。

**LA64 上踩到的一个坑**：该板既有 ELF 演示（`elf_demo.c`）往 `/mnt/ram/hello`
写 6 392 B 的 ELF，与 VM 示例同名。先写 `.arkvm` 再被 ELF 覆盖后，
`vm run /mnt/ram/hello` 报 `[VM] not a valid .arkvm (rc=-2, 6392 B)`。
处理方式是 LA64 档把镜像落到 `/mnt/ram/hello.arkvm`，不去改别人的 ELF 演示；
已用临时回读诊断确认 boot 时写后立即读 9 608 B 全对（`first_bad=4294967295 bad=0`）。

## 6. 构建

```bash
# 全功能档（同时开了 ELF / mini / 软总线等）
make -f example/qemu_riscv32/Makefile USE_ARKVM=1 -j8
make -f example/qemu_riscv32/Makefile USE_ARKVM=1 run

# LoongArch64 档（同一份 hello.arkvm，验证跨架构）
make -f example/qemu_loongarch64/Makefile USE_ARKVM=1 -j8
```

`example/qemu_loongarch64/Makefile` 的追加块必须放在 `SRCS_C` / `INCLUDES`
的 `:=` 定义**之后**——这两处是立即赋值，之前 `+=` 的内容会被整体覆盖
（实现时踩过一次，表现为链接期凭空少符号）。

`USE_ARKVM=1` 时 Makefile 做三件事：加 `-Ikernelsrc/components/arkvm`、
把两个源文件追加到 `SRCS_C`、给 `main.o` 挂上 `.arkvm` blob 头依赖。

**Windows 上的一个坑**：blob 规则里的 `python ...` 末尾必须带 `;`。
MinGW make 3.82 对"没有 shell 元字符"的命令走 CreateProcess 快路径，
本机 python 装在含非 ASCII 字符的目录里，快路径定位不到，报
`process_begin: CreateProcess(NULL, python ...) failed` / `make (e=2)`。
加上分号后交给 sh 按 PATH 解析就正常。

## 7. 隔离强度说清楚

隔离是**两层**的，缺一层都不成立：

* **语义层（解释器）**：guest 的每一次取指、访存都过边界检查（`load-oob` /
  `store-oob` / `stack-overflow` / `illegal`），越界只是 VM 自己 fault 掉。
  这层的保证强度等于解释器正确性。
* **硬件层（宿主给的窗口）**：arena / 栈 / 镜像缓冲全是静态数组，落在本任务的
  内存窗口里。打开 `ARKRTOS_USE_MPU`（后端 MPU/PMP）或 `ARKRTOS_USE_PAGING`
  （后端 TLB/PLV）后，**解释器自己出内存错误**（漏判一次写、指针算错）时，
  越界访问会触发 fault，被 trap 收敛成陷阱码，**崩溃不穿透内核**。
* 所以正确说法是"解释器是逻辑沙箱，宿主再套一层硬件窗口"，而不是"隔离强度
  只有解释器正确性"：前者是解释器的职责边界，后者把宿主那层抹掉了。
* 关掉 MPU/PAGING 的构建里只剩语义层，这时才退化成纯逻辑沙箱——这一点在
  `Kconfig` 里是显式开关，不是隐含默认。

容量账（Cortex-M 口径，见 ark_vm `docs/体积与性能基线.md`）：M2/M3 档 core 4.0 KB；
M4 收 Linux 人格后 core **7 088 B**（+2 892），每实例 `arkvm_vm` **512 B**（+24），
仍是 arena（默认 20 KB）+ 内核栈（默认 3 KB）。

## 8. 关闭档零变化（核对口径）

`ARKRTOS_USE_ARKVM=0`（默认）时，与 HEAD `9999830` 同机同日构建核对：

| 项 | 结论 |
|---|---|
| `nm` 符号表（按 `type name` 排序） | 1 293 项**逐行相同**（diff 0 行） |
| text / data / bss | 237 280 / 144 / 627 204，**相同** |
| `.text` 逐字节 | 仅 12 字节差异，全部落在 `__DATE__`/`__TIME__` 字符串（`22:34:07` vs `22:38:39`） |

本仓库没接 `SOURCE_DATE_EPOCH`，所以"逐字节相同"只能按上面的口径说：
**除编译时间戳外无差异**。

## 9. 未测项与后续

| 项 | 状态 |
|---|---|
| `qemu_loongarch64` 上输出一致 | **已验**：`USE_ARKVM=1` 实跑得到同一份 guest 输出（`hello, ark_vm` / `[VM] exit 0`）与三条负对照；差异只有任务 id 与镜像路径（`/mnt/ram/hello.arkvm`）。逐字节比对需剔除这两项与 `__DATE__/__TIME__` |
| `qemu_loongarch64` 关闭档（`USE_ARKVM=0`）仍可构建 | **已验**：干净构建通过，`arkvm` 源不进编译 |
| F427 / F401 实机（含 16 KB arena 档） | **未测**：手边无板 |
| 100 次启停无栈/arena 泄漏 | **未做**：本轮只做了单次启停与空态核对 |
| `ci_gate` 131 项全量门禁 | **未跑**：本轮只跑局部构建 + QEMU 取证 |

后续（M3）：宿主段服务（时间/随机/文件/网络）、多实例并发与互相隔离的负对照、
阻塞语义、`vm stat` 读数扩展、遗言格式与既有崩溃解析工具对齐。

~~另记一条既有缺陷~~ **已修（2026-12-03，见 §10.4）**：`example/qemu_riscv32` 的 U 模式
任务（优先级 12）会因 `arkrtos_board_putc` 在 U 模式执行 `csrrc mstatus` 而
`mcause=2`，陷阱出口重启后再次触发，形成刷屏并饿死 `task_fs` 与 shell。
在 HEAD 上同样复现（20 s 内 2 294 条 `[PMP] fault`），**不是** ark_vm 改动引入的。
§10 的读数是修复后**未做任何临时摘任务/改优先级**取得的。

---

## 10. M3：系统服务接线与开机自检（2026-12-03）

### 10.1 接线方式

| 层次 | 落点 | 说明 |
|---|---|---|
| 号段归属 | `arkvm_svc_owns(nr)` | `0x10..0x2F` 与单号 `0x30` 交中枢；其余仍走 port 回调 |
| 实例 | 每 VM 一个 | 装载成功后 `attach`，退出/kill 前 `detach`；对象、fd、等待登记不跨实例 |
| 文件 | `arkrtos_vfs_app_*` | open/read/close/seek/stat/unlink/mkdir；**写一律 `ARKVM_EROFS`** |
| 网络 | 8 个回调置 0 | 未接 LwIP，guest 得 `ENOSYS`，按能力降级 |
| 时钟 | `arkrtos_kernel_tick * ARKRTOS_TICK_PERIOD_US` | 500 µs 节拍，微秒级够服务超时用 |
| 阻塞 | 服务回 `-EAGAIN` | core 退 pc、`blocks++`、置 `blocked`、调 `port->yield`；宿主看到 `blocked` 用 `arkrtos_task_wait_internal(1)` 真睡 1 ms，成功唤醒记 `wakes` |

容量（`arkvm_amalgam.h`，可按板覆盖）：`MAX_OBJECTS 8`、`MAX_INST 4`、
`MAX_FD 8`、`MQ_BYTES 256`、`POOL_BLOCKS 256`。

`ark_vfs` 的 errno 是自家编号（`-1 = NOENT`、`-2 = INVAL`，与 Linux 相反），
`arkvm_fs_err()` 显式翻译成 `ARKVM_E*`——不翻的话，应用会把"文件不存在"
读成"参数非法"。

### 10.2 开机自检（不依赖终端输入）

- `svc_demo.arkvm`（12 192 B 容器 / 12 064 B payload）编进镜像，由 `task_fs` 写
  `/mnt/ram/svc_demo.arkvm`；
- 新增 `task_vmdemo`（优先级 14、8 KB 栈）：阻塞 2 s 等 blob 落地，然后调
  `arkrtos_arkvm_shell_cmd(3, {"vm","run","/mnt/ram/svc_demo.arkvm"})`——
  与手敲 `vm run` **同一条路径**，不是另开的后门；
- `[VM]` 收尾新增一行 `[VM] stat insns=… ecalls=… traps=… blocks=… wakes=…`：
  `vm stat` 要看实例活着，而演示跑完就退出，这行补上"跑完之后的现场"。

之所以不用交互式输入取证：这台机器上 QEMU 会把管道里的按键攒成一批投给
16550，FIFO 只有 16 深，32 个字符恰好丢一半（实测 `rx=16`），命令拼不完整。
开机自检是确定性的，读数也不依赖终端。

### 10.3 两目标读数

`qemu_riscv32`（rv32imac）：

```text
[ARKVM] write svc_demo rc=0 bytes=12192
[VMDEMO] boot self-test: vm run /mnt/ram/svc_demo.arkvm
[VM] running /mnt/ram/svc_demo.arkvm as task 9, 12064 B image, 20480 B arena
[event] wait=0 bits=1
...（25 行，与 ark_vm tests/golden/svc_demo.txt 完全一致）
[sync] mutex-destroy=0
[VM] stat abi=arkvm insns=36119 ecalls=69 traps=0 blocks=5 wakes=2
[VM] exit 0
```

`qemu_loongarch64`（lp64d）：

```text
[ARKVM] write svc_demo rc=0 bytes=12192
[VMDEMO] boot self-test: vm run /mnt/ram/svc_demo.arkvm
[VM] running /mnt/ram/svc_demo.arkvm as task 7, 12064 B image, 20480 B arena
...（同一份 25 行）
[VM] stat abi=arkvm insns=36119 ecalls=69 traps=0 blocks=5 wakes=2
[VM] exit 0
```

三件事同时被这组读数证明：

1. **同一份 guest 二进制**在 rv32 与 LA64 上输出逐行一致（`diff` 0 行）；
2. **指令数逐位相同**（`insns=36119`、`ecalls=69`），解释器在两目标上没有
   "本地实现差异"；
3. `blocks=5 / wakes=2` 非零 = 服务真的回过 `EAGAIN`、VM 真的让出并再被唤醒
   （`[sem] timeout=-110`、`[timer] wait=0` 就是这两类等待）。

### 10.4 过程中修的两处

| 问题 | 现象 | 修法 |
|---|---|---|
| U 模式任务打印踩 `csrrc`（**先在缺陷**，HEAD 即复现） | `[PMP] fault mcause=2 mtval=0x30053573` 无限刷屏，FS/shell 被饿死 | `arkrtos_board_putc` 增加 `board_putc_can_lock()`：按任务表 `is_priv` 判定（与 port 决定 `mstatus.MPP` 同源），U 模式跳过临界区；trap 上下文 MIE 已关也跳过 |
| 自检任务栈不够 | LA64 上 `[STK] task 4: stack bottom flag overwritten`，随后 `vm run` 无任何输出 | 2 KB → 8 KB（装载要过 VFS 读 + 控制台格式化） |

修复后 `[U] round=1..5` 与三条 PMP 负对照逐条出现，不再刷屏。

### 10.5 未测与已知

| 项 | 状态 |
|---|---|
| FS 自检偶发失败 | **已知，非本次引入**：`[FS] format rc=-1 last_error=-28`（ENOSPC）约 1/6 概率；用 HEAD + 同一 putc 修复的 pristine 构建同样复现。失败那次不写 blob，自检自然报 `[VM] read … rc=-1`，重跑即好。根因未查（ram-NOR 与 littlefs 的时序），留待单独处理 |
| 真板 | **未测**：手边无板，QEMU 读数不能替代板上时序 |
| 多实例并发 | **未测**：中枢容量是 8 对象 / 4 实例 / 8 fd，本轮只跑单实例 |
| 网络服务 | **未接**：`net_*` 全 0，guest 得 `ENOSYS` |
| 控制台整行原子性 | **既有竞态，非本次引入**：`arkrtos_console_lock()` 自旋超过 `ARKRTOS_CONSOLE_SPIN_LIMIT` 时按“绝不丢输出”放行，此时另一上下文的一行日志可能插进别的行中间。整机高负载（全量门禁 + 并行会话）时 `linux-abi` 门禁偶发 `[sig] check 通过条数 30 != 31`；同一镜像单跑 3/3 全过（31 条齐全）。读数没丢，是行被劈开。vmdemo 只是又多了一个写者；同一镜像单跑 3/3 全过，说明它并非必然触发 |



---

## 11. M4b：`vm run --linux`（Linux 人格接线，2026-12-04）

### 11.1 接线方式

| 层次 | 落点 | 说明 |
|---|---|---|
| 内核侧 | `arkrtos_arkvm.c` | 槽位多一个 `abi` 字节，装载时塞进 `boot.abi`；**默认 `ARKVM_ABI_ARKVM`**，只有显式 `--linux` 才换人格 |
| 命令解析 | `arkvm_cmd_run()` | 选项只认路径之前的 `--linux` / `--`；未知选项报 `vm run: unknown option '<opt>'`；路径之后原样透传给应用 |
| 读数 | `[VM] stat` 与 `vm stat` | 都多一列 `abi=arkvm|linux`，用来区分这次跑的是哪种人格 |
| 示例 | `example/qemu_riscv32/arkvm/lx_demo.arkvm` | ark_vm `tests/linux/uname01` 的容器（2 368 B，payload 2 240 B），rv32 与 LA64 两档**共用同一份** |

选项解析顺序是刻意的：`vm run --linux app.arkvm -v` 里 `-v` 归应用；
要给应用一个叫 `--linux` 的参数，用 `vm run -- app.arkvm --linux`。

### 11.2 两目标读数

`qemu_riscv32`（rv32imac），`USE_ARKVM=1`，开机自检：

```text
[ARKVM] write lx_demo rc=0 bytes=2368
[VMDEMO] boot self-test: vm run --linux /mnt/ram/lx_demo.arkvm
[VM] running /mnt/ram/lx_demo.arkvm as task 9, 2240 B image, 20480 B arena
ok   uname -> 0
ok   sysname = Linux
ok   machine = riscv32
ok   uname(bad ptr) -> -EFAULT
ok   getpid -> 1
ok   gettid -> 1
ok   set_tid_address -> 1
ok   sched_yield -> 0
ok   getcwd -> "/"
ok   getcwd(1-byte buf) -> -ERANGE
PASS uname01
[VM] stat abi=linux insns=1762 ecalls=42 traps=0 blocks=0 wakes=0
[VM] exit 0
```

同一份容器在 `qemu_loongarch64`（lp64d）上：

```text
[VMDEMO] boot self-test: vm run --linux /mnt/ram/lx_demo.arkvm
[VM] running /mnt/ram/lx_demo.arkvm as task 12, 2240 B image, 20480 B arena
...（同一份 11 行）
[VM] stat abi=linux insns=1762 ecalls=42 traps=0 blocks=0 wakes=0
[VM] exit 0
```

两档逐行 `diff`：**只有任务 id 不同（9 vs 12），其余 0 行差异**；`insns`、
`ecalls` 逐位相同。guest 输出与 ark_vm 仓库 `tests/golden/linux/uname01.txt`
**逐字节一致**（11 行，含 `PASS uname01`）。

自检顺序上先跑 `lx_demo` 再跑 `svc_demo`：前者一次性退出，跑完槽位立刻空出来，
后者才拿得到唯一那个槽。

### 11.3 未测与已知

| 项 | 状态 |
|---|---|
| 交互式负对照（`vm run --bogus`、`vm run --linux` 缺路径） | **未测**：QEMU 串口 FIFO 只有 16 深，管道输入会丢一半字符（见 §10.2），命令拼不完整。代码里两条分支都在，但没有实跑读数 |
| `vm stat` 的 `abi=` 列 | **未单独取证**：`[VM] stat` 收尾行用的是同一个三元表达式，两档已各自打出 `abi=linux` / `abi=arkvm` |
| 真 musl 静态二进制 | **仍不支持**：本档只有 RV32I(+M)，musl 启动要 `sc.w.aqrl`（A 扩展）与 C 扩展解压，属新判据 |
| 真板 | **未测**：手边无板 |
| 应用参数透传（`vm run --linux app a b`） | **未测**：需要一个会读 `argc/argv` 的 guest，本轮示例没带 |

---

## 12. M5 / ark_vm 0.1.0：同步方式与读数（2026-12-06）

### 12.1 同步不再靠手工拷贝

`kernelsrc/components/arkvm/` 里的 `arkvm_amalgam.h` / `.c` 是 ark_vm
`tools/amalgamate.py` 的产物。此前没有同步工具、没有 `VENDOR.md`、门禁里
也没有任何漂移检查——副本和源仓库脱钩了没人知道。现在补齐三件：

| 落点 | 作用 |
|---|---|
| `tools/sync_arkvm.py` | `--src` / `--apply` / `--check`（漂移退出码 2）。它在源仓库里**现跑一遍 amalgamate**，只同步两个产物文件；适配层 `arkrtos_arkvm.c/.h` 是 RTOS 自己写的，不在同步范围 |
| `kernelsrc/components/arkvm/VENDOR.md` | 源路径、版本、guest ABI、commit、工作区是否干净、同步日期、文件数 |
| `kernelsrc/include/arkrtos_arkvm_sync.h` | 生成头：`ARKRTOS_ARKVM_COMMIT(_FULL)` / `_DIRTY` / `_VERSION` / `_ABI_VERSION`。控制台 `vm info` 打的就这一份，不手工维护 |

`vm info` 是本次新增的子命令：

```text
ark@arkrtos:~$ vm info
ark_vm 0.1.0 (2f3b41a) guest-abi=1
  arena=20480 B stack=3072 B slots=1 image-max=24576 B
```

为什么版本必须由工具写：softbus 那边已经出过假版本号（组件到 `18c6ccf`、
控制台还报 `915c4ac`）。手工维护的"权威版本"必然过期。

### 12.2 0.1.0 带来什么（对内核而言）

API 兼容性先核过，才允许替换：`struct arkvm_vm` / `arkvm_port_t` /
`arkvm_boot_t` 两版**逐字节相同**；头文件真实差异 43 行、**纯新增**
（`arkvm_range_ok` / `arkvm_in_guard` / `arkvm_run_burst` 与若干公有声明）。
适配层只用公有 API（含保留的 `arkvm_run(4096)`），因此新产物是 drop-in 替换。

源侧增量（详见 ark_vm `CHANGELOG.md` 0.1.0）：

* **热路径改造**：偏移空间基址、取指快窗口（`fok`）、按需译码
  （`RD/RS1/RS2/F3/F7`）、对齐整字访存（`ARKVM_NO_ALIGN4`）、
  `lui/addi + lw/sw` 融合（`ARKVM_NO_FUSE`）、`addi` 快速路径。
  宿主 PC 读数 133~183 MIPS；相对 M1 1.90×/2.00×/2.10×——**2.0× 未稳定达成，
  源仓库如实记为未达**；Cortex-M4 core 体积 8 888 B；`sizeof(arkvm_vm)`=512 B。
* **Linux ABI 子集人格**：`vm run --linux` 背后是 34 个系统调用号 + 9 个
  golden 用例 + `tools/linux_abi_gate.py`。RTOS 侧本轮没改号表，`lx_demo`
  的 11 行输出与 `tests/golden/linux/uname01` 仍逐字节一致。
* **基准套件** `apps/bench` + `tools/bench.py`：四组 950 632 574 条指令。
  它跑在宿主上，不进内核镜像。
* 源侧已知限制：预译码缓存档未实现；板级 MIPS 与装载耗时未测（无板）；
  `-flto` 未打通。

### 12.3 门禁：`tools/arkvm_gate.py`（ci_gate 项 `arkvm`）

双目标（`qemu_loongarch64` / `qemu_riscv32`）各跑一次开机自检，判据全落在
串口读数上：三份 blob 写入 `rc=0`、`vm info` 与生成头一致、guest 逐行
sentinel、两次 `[VM] exit 0`、无 `UNEXPECTED`/`FATAL`。另有 `arkvm-vendor`
项做树内对账（生成头 vs `VENDOR.md`），需要源仓库逐字节比对的
`sync_arkvm.py --check` 不进 CI。

本次实测（同一棵树上 LA64 3 次、RV32 5 次）：

```text
LA64  lx_demo   insns=1762  ecalls=42 traps=0 blocks=0 wakes=0   （3/3 相同）
LA64  svc_demo  insns=36119 ecalls=69 traps=0 blocks=5 wakes=2   （3/3 相同）
RV32  lx_demo   insns=1762  ecalls=42 traps=0 blocks=0 wakes=0   （5/5 相同）
RV32  svc_demo  insns=36117~36119 ecalls=67~69 traps=0 blocks=3~5 wakes=2
```

**口径订正**：§10.3 曾写"指令数逐位相同（36119/69）、解释器在两目标上没有
本地实现差异"。前半句只在**没有阻塞等待**的 guest 上成立——`lx_demo` 是
确定量（1762/42，5/5 相同）；`svc_demo` 里 `[sem] timeout` / `[timer] wait`
的轮数与调度时机有关，实测 insns 会差 2、ecalls 差 2、blocks 差 2。真正
跨目标恒等的是 **linux 那一行**（门禁按逐字相同判），svc_demo 只钉
`traps=0`、`wakes=2` 与一个窄区间（见门禁脚本常量）。

反假绿：每次运行做 7 种日志变异（insns 归零 / traps=1 / 删 write 行 /
PASS 改名 / exit 改 1 / 版本改 9.9.9 / 删 mq 行）必须各自判红，另加一条
跨目标变异（RV32 的 linux 行 insns+1 必须红）。

已知干扰照旧：ram-NOR 上 littlefs `format` 偶发 `last_error=-28`（ENOSPC，
约 1/5 启动），那一轮 blob 不落盘；门禁**只对这一种**失败重试 3 次，
其它任何失败直接红。根因仍留案（见 §10.5）。

### 12.4 未测

| 项 | 状态 |
|---|---|
| 板级 MIPS / 装载耗时 | **未测**（无板）；QEMU 的 MIPS 不能替代 |
| `ARKVM_NO_ALIGN4` / `ARKVM_NO_FUSE` 关掉后的等价性 | 源仓库侧已逐位核对五份镜像；RTOS 侧未单独跑关档对照 |
| 多实例（`ARKRTOS_ARKVM_MAX>1`） | **未测**，与 §10.5 同一欠账 |

## 13. 0.2.2 同步 + MCU 档接入（2026-12-07）

### 13.1 为什么这一步不能只换文件

0.2.2 的产物与仓库里那份 0.1.0（`ARKVM_INS_COUNT` 41）有三处**语义**差异，
不是"多几条指令"：

| 变化 | 内核侧必须做的事 |
|---|---|
| 产物自带 `memcpy/memset/memmove/memcmp` | 宿主已经提供这些符号的档（`libc_shim.c`）必须加 `-DARKVM_LIBC_SKIP_MEM=1`，否则重复定义 |
| 新增 `ARKVM_NO_LINUX` 裁档 | 裁档后 `--linux` 会被核心判 `IMG_ERR_PARAM`；适配层要在**读镜像之前**明确拒绝并说明原因 |
| RVC/M/A 扩展使指令数 41→52 | 适配层按新 `arkvm_fetch()`（3 参）与追加的 trace 字段编译；`vm info` 的来源版本取自生成头 |

同步仍走 `tools/sync_arkvm.py`（`--apply` 后 `--check` 必须"一致"）。
`VENDOR.md` 的「来源」改成**长期可引用**的形式（仓库 + commit），同步时的
临时检出路径单列一行——临时路径几天后就不存在，拿它当来源会把读者引到空目录。

### 13.2 MCU 档的三件事

**（a）`vm` 是 shell 命令 ⇒ 必须开 SHELL，而 SHELL 依赖 VFS，VFS 依赖 BLK。**
板级配置在 `board/qemu_mps2_an386/arkrtos_board_config.h` 末尾加了一段
`#if defined(ARKRTOS_BOARD_WITH_ARKVM)`：打开 BLK / VFS / SHELL / ARKVM，
关掉 PROCFS（`vm` 不读 `/proc`，开着只花 flash）。默认构构建不定义这个宏，
整段不生效。

**（b）VFS 命令族原来被 `ARKRTOS_USE_FS` 包着，这是门控错位，本轮修正。**
`kernelsrc/shell/arkrtos_shell_fs.c` 里 `ls/cat/mount/rm/...` 这些命令走的是
命名空间（VFS），与"littlefs 卷门面"（FS）不是一回事；原先它们套在
`#if ARKRTOS_USE_FS` 里面、再套一层 `#if ARKRTOS_USE_VFS`，于是"开 VFS、
关 FS"的档拿不到这些命令，还会因为命令表引用了这些符号而**链接失败**。
现在 VFS 那一族只受 `ARKRTOS_USE_VFS` 门控，FS 段只留 `fs` 命令本身。
MCU 档因此不需要把 littlefs 编进来（省 ~30 KB flash），也没有假卷可挂。

**（c）Cortex-M4 控制台只能轮询。** `start.S` 的向量表只有 16 条内核异常，
没有外部 IRQ 入口，`board/qemu_mps2_an386/drvuart.c` 按 CMSDK APB UART0 的
`STATE.RXFULL` 轮询收、按 `STATE.TXFULL` 轮询发，与 LA32 参考目标同一判断。
已知边界：批量灌入会丢字节（人敲命令不受影响），写进驱动注释。

**（d）设备树。** shell 的 `dt` 命令无条件引用 `arkrtos_dt_count/model/node`，
缺实现就链接失败，而不是"这台机器没有外设"。新增 `dts/qemu_mps2_an386.dts`
（两段 SRAM + 一个 CMSDK UART0，没有 NOR/看门狗——写了就是假描述）并由
`tools/dts/dtc_lite.py` 生成 `board/qemu_mps2_an386/arkrtos_dt.c`，进
`devicetree-generated` / `devicetree-dtb` 两项门禁。

### 13.3 容量账（RAM，不是 flash）

MCU 档的旋钮全在 `example/qemu_mps2_an386/Makefile` 顶部，默认档是
"QEMU 上三份示例都跑"的口径：

| 项 | QEMU 默认档 | 说明 |
|---|---|---|
| `ARKRTOS_ARKVM_ARENA_BYTES` | 16384 | 每实例 arena |
| `ARKRTOS_ARKVM_STACK_BYTES` | 6144 | VM 宿主任务栈（2 KB / 3 KB 实测不够，LASX 帧 2080 B；T109 起 3072→6144） |
| `ARKRTOS_ARKVM_IMAGE_MAX` | 16384 | 装载缓冲上限（最大示例 12 192 B） |
| `g_arkvm_svc` | ≈3060 | 系统服务调用帧，随产物固定 |
| `ARK_RAMFS_FILE_CAP` | 16384 | ramfs 单文件上限（默认 512 B 装不下） |
| `ARK_RAMFS_MAX_FILES` | 3 | 三份示例同时在场 |

实测（`arm-none-eabi-size`）：

```text
默认档  text 151 588  data 224  bss 130 560
裁档    text 144 616  data 224  bss 130 560   （text −6 972 B：lx blob + Linux 号表）
```

bss 里 VM 自己的部分：arena 16 384 + image 16 384 + stack 3 072 + svc 3 060
= **38 900 B**；`g_nodes`（ramfs 三份镜像的 RAM 副本）= 49 392 B；其余
≈42 KB 是内核 + shell + VFS + 演示任务栈。

对 STM32F401（96 KB RAM）的结论要分两句话说清楚：

* **机制放得下**：38.9 KB（VM）+ 12.3 KB（一份镜像的 ramfs 副本）
  + 内核实测的 ~32 KB（扣掉演示任务栈）≈ 83 KB；
* **"三份示例同时驻留"放不下**：`ARK_RAMFS_MAX_FILES=3` 的 49 KB 副本是
  演示脚手架的成本，真机上应把镜像放进 flash/只读区直接装载，而不是先
  复制进 ramfs——这正是 0.3.0 流式装载要解决的问题，本轮不冒充已解决。

flash 口径：裁档在 Cortex-M4 `-O2` 上省 6 972 B（含 lx blob 与 Linux 号表）；
源仓库给的 `-Os`/Cortex-M3 单测口径是号表本身 2 964 B，两者基准不同，
不要互相引用。

### 13.4 实跑读数（`-M mps2-an386 -cpu cortex-m4`）

默认档：

```text
[FS] vfs_init rc=0
[ARKVM] write hello    rc=0 bytes=9608
[ARKVM] write svc_demo rc=0 bytes=12192
[ARKVM] write lx_demo  rc=0 bytes=2368
ark_vm 0.2.2 (6356d39) guest-abi=1
  arena=16384 B stack=3072 B slots=1 image-max=16384 B
  personalities: arkvm=on linux=on
[VM] running /tmp/hello.arkvm ... 9480 B image
[VM] stat abi=arkvm insns=429   ecalls=2  traps=0 blocks=0 wakes=0     → exit 0
[VM] running /tmp/lx_demo.arkvm ... 2240 B image
[VM] stat abi=linux insns=1762  ecalls=42 traps=0 blocks=0 wakes=0     → exit 0
[VM] running /tmp/svc_demo.arkvm ... 12064 B image
[VM] stat abi=arkvm insns=36118 ecalls=68 traps=0 blocks=4 wakes=2     → exit 0
```

**同一个 rv32i 容器在三处跑出同一条 `abi=linux insns=1762 ecalls=42`（LA64 /
RV32 / Cortex-M4）**，这是"一次编译、到处运行"跨架构的证据；svc_demo 那行
含阻塞等待，读数有 ±1~2 的抖动（见 §12.3 口径订正），门禁只钉区间。

裁档（`ARKVM_NO_LINUX=1`）：

```text
[ARKVM] write hello    rc=0 …  svc_demo rc=0            （没有 lx_demo）
  personalities: arkvm=on linux=off (trimmed)
[VMDEMO] linux personality trimmed …, expecting rejection:
vm run: --linux not available in this build (ARKVM_NO_LINUX=1)
[VM] stat abi=arkvm insns=429 … → exit 0
[VM] stat abi=arkvm insns=36118 … → exit 0
```

"期望拒绝"那一行是**真的发了一次命令**：拒装路径只有被走过才算验证过。
裁档里 linux 人格的 guest 输出一行都不许出现，门禁做反向断言。

### 13.5 门禁扩展到四目标

`tools/arkvm_gate.py` 现在默认跑四个目标：`loongarch64`、`riscv32`、
`mps2_an386`、`mps2_an386_nolinux`。两套 MCU 构建用**独立构建目录**
（`BUILD=build/qemu_mps2_an386_nolinux`），否则 CFLAGS 指纹会互相顶掉、
后构建的那套把前一套的镜像覆盖掉，判读就张冠李戴。

判据仍是"喂一份串口日志给纯函数"，档位差异全部写在三个 `PROFILE_*` 数据块里
（跑几支、人格顺序、哪一行的读数必须逐位相同、裁档该出现哪些固定文本）。
反假绿照旧 7 条变异，只是按档位替换目标行；裁档多一条反向变异（把
`linux=off` 改成 `linux=on` 必须判红）。

### 13.6 未测与已知

| 项 | 状态 |
|---|---|
| 真板（STM32F401 / 任意 M4 板） | **未测**：只在 QEMU mps2-an386 上跑过；轮询串口的丢字节边界同理 |
| 三份镜像同时驻留的 F401 配置 | 算下来放不下（§13.3），不是"没试"，是**结论** |
| `stm32f401` Keil 工程接入 | **未做**：那条工程本机无法编译验证，硬改等于交付未验证的构建 |
| mps2 上的 `fs` 命令族 | 关档（没有块设备、没有 littlefs），`fs` 命令不存在，这是设计 |

## 14. 0.4.0 同步（2026-12-11）

内核 vendored 副本从 0.2.2 升到 **0.4.0（源 `ee7bba4`）**，走的仍是唯一入口
`tools/sync_arkvm.py --src <ark_vm> --apply`；`kernelsrc/components/arkvm/VENDOR.md`
与 `kernelsrc/include/arkrtos_arkvm_sync.h` 一同更新版本 / commit / ABI，`ci_gate`
的 `arkvm-vendor` 项逐字校验这三处一致。

### 14.1 为什么不是「回填 0.2.2」

本页 §12/§13 与 `ark_tcp协议栈接入.md` 都曾记过「源仓库 HEAD 只有 0.1.0，0.2.2
的 commit 已不存在」。**那条是误判**：本地 `ark_vm` 仓库没 `git fetch`，工作区停在
0.1.0；远端 `origin/master` 早已推进到 0.4.0，历史
`2f3b41a(0.1.0) → 8059924(0.2.1) → 6356d39(0.2.2) → 16de1e0(0.3.0) →
e3e8cdd(0.3.1) → c98de78 → 5f16f08(0.3.2) → 986217d(0.3.3) → ee7bba4(0.4.0)`
完整。取证：`6356d39` 的 `dist/arkvm_amalgam.{h,c}` 与内核 vendored 的 0.2.2
副本归一化后**字节相同**，证明两者本来就是同一份历史。

本机确实做过一次反向重建（把内核两份 amalgam 拆回源码），它只留在 `ark_vm`
的本地分支 `backfill-022`，**未推送**，也已无用：那条分支基于 0.1.0 树，缺
0.3.x/0.4.0 的测试与工具，严格劣于上游。

### 14.2 0.4.0 对内核的接口面

`arkvm_port_t`（`ctx` / `svc` / `console_write` / `yield` / `time_us` / `fault`
/ `rng` / `#if ARKVM_TRACE trace`）**未变**，`ARKVM_INS_COUNT` 仍 52，guest ABI
仍 1 —— 所以适配层 `arkrtos_arkvm.c` 与 `.arkvm` 容器格式都不用改，风险只落在
读数上。源侧增量主要是 `sdk/u64.c`、`tests/test_multi.c`、`tests/test_stream.c`、
`tools/arkdev.py`、`tools/stream_gate.py`，以及 `svc/arkvm_svc.c` 与
`tests/baremetal_qemu/*`（新增 `arm-cm3/board.c`）。

### 14.3 读数（`tools/arkvm_gate.py` 四目标，2026-12-11）

```
== loongarch64 ==          PASS（第 1 次启动）  日志变异自检 7/7
== riscv32 ==              PASS（第 1 次启动）  日志变异自检 7/7
== mps2_an386 ==           PASS（第 1 次启动）  日志变异自检 7/7
== mps2_an386_nolinux ==   PASS（第 1 次启动）  日志变异自检 7/7
跨目标一致性：PASS        跨目标判据变异自检 1/1
ARKVM-GATE OK
```

linux 人格那条 `[VM] stat abi=linux insns=1762 ecalls=42 traps=0 blocks=0 wakes=0`
在 0.4.0 下**逐字未变** —— 这条判据本来就是拿来钉死解释器行为的，升级没动它，
所以「门禁还是绿的」这件事本身是有效读数，不是放宽阈值换来的。

### 14.4 门禁自身的构建环境

`arkvm_gate.py` 的 `build()` 现在自己注入环境：把 `ucrt64/bin` 与 msys2
`usr/bin` 前置进子进程 `PATH`、`TMP`/`TEMP`/`TMPDIR` 钉到 `D:/AItools/tmp`、
`make` 用绝对路径调用。根因见 [远程CI与门禁裁剪](远程CI与门禁裁剪.md) §2
「本机跑法的环境」：`riscv64-unknown-elf-gcc` 是 MSYS2 ucrt64 构建，`cc1` / `as`
依赖同目录 DLL，Git Bash 默认 `PATH` 里没有它时 gcc 会静默 rc=1，而且报错是
误导性的「Cannot create temporary file in C:\Windows\: Permission denied」。
