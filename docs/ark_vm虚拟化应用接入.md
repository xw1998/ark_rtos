# ark_vm 虚拟化应用（RV32I 解释器）接入

**[简体中文](ark_vm虚拟化应用接入.md) | English([ark_vm虚拟化应用接入.en.md](ark_vm虚拟化应用接入.en.md))**

本文记录 **M2**：把 [ark_vm](https://gitee.com/xw19981010/ark_vm) 这个 RV32I
应用级虚拟机接进 Ark RTOS，形成第五种应用形态——**虚拟化应用**。

一句话：**应用二进制只编一份（`.arkvm`），换个架构不用重编**；代价是解释执行
（慢）与"逻辑沙箱"（隔离强度 = 解释器正确性，不是 MPU/PMP/MMU 给的）。

## 1. 与其它应用形态的关系

| 形态 | 二进制份数 | 隔离 | 谁能写 |
|---|---|---|---|
| 原生 App（`svcapp`） | 每架构一份 | MPU / PMP | 终端用户 |
| 小程序（mini） | 每架构一份 | 同 App | 轻量脚本式功能 |
| 原生 ELF（`exec`） | 每架构一份 | MMU / PMP 窗口 | 终端用户 |
| 可下载模块（`ld`） | 每架构一份 | 无（内核态） | 内核/驱动开发者 |
| **`.arkvm`（本文）** | **一份，跨架构** | **解释器软件沙箱** | 终端用户 |

它**不取代**上面任何一种：`exec` 要的是性能，`ld` 要的是直接调内核 API，
`.arkvm` 要的是"同一份应用到处跑"。三者由各自的 Kconfig 开关选择，可以单开也可以同开。

## 2. 怎么开

`config/kconfig/Kconfig.features` 末尾新增 `menu "Application VM (ark_vm)"`：

| 符号 | 默认 | 含义 |
|---|---|---|
| `ARKRTOS_USE_ARKVM` | **n** | 总开关；`depends on ARKRTOS_USE_VFS`（VM 要从 VFS 读镜像） |
| `ARKRTOS_ARKVM_SHELL` | y | 注册 `vm` 命令。**故意不加 `depends`**：它只控制一条 shell 入口，与 VM 本体无耦合；带 `depends` 时依赖不满足会被 Kconfig 强制 n，命令直接消失（实现期踩过） |
| `ARKRTOS_ARKVM_ARENA_BYTES` | 20480 | 每实例线性 arena（最小 8192，最大 262144） |
| `ARKRTOS_ARKVM_STACK_BYTES` | 3072 | VM 任务自己的内核栈（不含 guest 栈，guest 栈在 arena 里） |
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
vm run <path.arkvm> [args...]   起一个实例（当前上限 1 个）
vm list                         列实例（状态 / 任务 id / 退出码）
vm kill [n|task id]             杀实例（默认第 1 个）
vm stat                         槽位与容量读数
```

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

这是**逻辑沙箱**，不是硬件沙箱：

* guest 的每一次取指、访存都过解释器的边界检查（`load-oob` / `store-oob` /
  `stack-overflow` / `illegal`），越界只会让 VM 自己 fault 掉。
* 但 guest 与内核**同在一个地址空间**：解释器有 bug（比如漏判一次写），
  guest 就能写坏内核内存。所以它**不能**替代 MPU/PMP/MMU。
* 结论写在这里也写进 ark_vm 的 README：要硬件级隔离用 `exec` / App；
  要"一份二进制跨架构跑"用 `.arkvm`，同时接受它的隔离上限。

容量账（Cortex-M 口径，见 ark_vm `docs/体积与性能基线.md`）：core **4.0 KB**，
每实例 RAM **480 B** + arena（默认 20 KB）+ 内核栈（默认 3 KB）。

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

**另记一条既有缺陷（不是本次改动引入）**：`example/qemu_riscv32` 的 U 模式任务
（优先级 12）故意触发 PMP 拒绝，陷阱出口把任务重启后再次触发，形成刷屏并饿死
优先级 13 的 `task_fs` 与 14 的 shell。在 HEAD 默认档上同样复现（20 s 内 2 294 条
`[PMP] fault`）。本文档里的 QEMU 读数是**临时**把该任务从注册表摘掉、并把 `task_fs`
提到优先级 8 后取得的，取证完已回滚，未入库；该示例缺陷留待单独处理。
