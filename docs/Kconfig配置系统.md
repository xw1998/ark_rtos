# Kconfig 配置系统

**[简体中文](Kconfig配置系统.md) | English([Kconfig配置系统.en.md](Kconfig配置系统.en.md))**

Ark RTOS 把"编什么、编多大"从散落在头文件里的 `#define` 收拢成一套和 Linux 同形的
Kconfig 菜单。它不引入任何第三方依赖：解析器、生成器、菜单编辑器都是本仓库
`tools/kconfig/` 下的纯 Python，随便一台装了 Python 3 的机器就能跑。

## 1. 设计基线

| 选择 | 做法 | 理由 |
|---|---|---|
| 语法 | Linux Kconfig 子集 | 用过内核的人不用学新东西 |
| 解析器 | 自研纯 Python（`kconfig.py`） | 无 pip 依赖，离线可构建 |
| 符号名 | **与 C 宏同名**，不加 `CONFIG_` 前缀 | 菜单里看到的名字就是代码里用的名字，没有翻译层 |
| 产物 | `kernelsrc/include/arkrtos_autoconf.h` | 一个头文件，内核和 SDK 都 include 它 |
| 覆盖 | 每个宏都包 `#ifndef` | 板级头（能力/资源）仍能覆盖；**工程宏已清零**，见 §8 |

符号 `ARKRTOS_USE_LWIP` 生成的就是：

```c
#ifndef ARKRTOS_USE_LWIP
#define ARKRTOS_USE_LWIP 1
#endif
```

## 2. 目录布局

```
Kconfig                        # 根菜单：mainmenu + 4 条 source
config/kconfig/
    Kconfig.features           # 功能门控（内核核心 / 同步 / 服务 / 可靠性）
    Kconfig.capacity           # 各类静态容量上限
    Kconfig.posix              # POSIX 层容量
    Kconfig.net                # lwIP 端口容量
    board/Kconfig.qemu_loongarch64  # MMU 档板级层：几何 / 时钟 / 能力（只给 genboard.py 读）
config/arkrtos_defconfig       # 共享头的来源（= F427 例程配置，Keil 工程用它）
config/stm32h743_defconfig     # H743 GCC 工程的 per-build 基座
config/stm32f427_gcc_defconfig # F427 GCC 工程的 per-build 基座（只差 RTSTAT/SECCHECK=n）
config/minimal_defconfig       # 实测最小档（每个选配都关；体积读数见 [功能开关](功能开关.md)）
config/minimal_noshell_defconfig # 最小档 + 关掉 Shell（≈37.8 KB 那一行）
config/qemu_loongarch64_defconfig # MMU 档板级取值（→ board/qemu_loongarch64/arkrtos_board_config.h）
kernelsrc/include/arkrtos_autoconf.h   # 生成产物（入库）
tools/kconfig/
    kconfig.py                 # tokenizer + 递归下降求值 + 定点求解
    genconfig.py               # 生成 autoconf.h，兼 --check
    genboard.py                # 生成 MMU 档板级头，兼 --check（§9）
    menuconfig.py              # 行式配置编辑器（--script 可测）
```

> 注意：Windows 文件系统大小写不敏感，仓库根不能同时存在名为 `Kconfig` 的文件和
> 名为 `kconfig/` 的目录，所以四个菜单片段放在 `config/kconfig/` 而不是根目录。

## 3. 注入点

`kernelsrc/include/arkrtos_types.h` 是内核和 SDK 每个翻译单元都会到达的最底层头，
生成文件在那里被 include：

```c
#include <arkrtos_autoconf.h>
```

放在这一层，是为了让 App 侧（POSIX / socket 的容量宏）和内核侧看到同一套值。

**三处 include 都用尖括号**（`arkrtos_types.h:15`、`arkrtos_features.h:31`、
`ark_shell/ark_shell_config.h:12`）。这不是风格问题：GCC 工程要在 `-I` 最前面插一份
per-build 头去遮住共享头（§8），而 `#include "…"` 会**先搜包含者自己的目录**，
再走 `-I`，`-I` 排在前面也遮不住。实测症状是「改了 defconfig 没有任何变化」。

## 4. 用法

```bash
# 列出全部符号及其当前值
py -3 tools/kconfig/genconfig.py --list

# 从默认值生成头文件（--kconfig 默认取 cwd 下的 Kconfig：在子目录里跑必须显式给）
py -3 tools/kconfig/genconfig.py --kconfig Kconfig --defconfig config/arkrtos_defconfig \
      --out kernelsrc/include/arkrtos_autoconf.h

# 校验已入库的头文件是否与 Kconfig + defconfig 一致（CI 用）
py -3 tools/kconfig/genconfig.py --kconfig Kconfig --defconfig config/arkrtos_defconfig \
      --out kernelsrc/include/arkrtos_autoconf.h --check

# 交互式改配置（也可 --script 喂脚本，便于自动化）
py -3 tools/kconfig/menuconfig.py --defconfig config/arkrtos_defconfig
```

`--savedefconfig` 可把当前配置回写成 defconfig；`--olddefconfig` 用旧配置补齐新符号。

### 4.1 未激活的 int 生成的是「默认值」，不是下界（2026-11-17）

`depends on` 不满足的 `int` / `hex` 符号在生成的 `arkrtos_autoconf.h` 里仍然要有一个
**能用的字面量**，因为 `-D` 覆盖父开关是允许的用法：`-DARKRTOS_USE_SHELL_AUTH=1`
打开的子开关参数，配的却是 defconfig 里把它关着的那棵树。

早期实现让未激活的 `int` 走哨兵 `0`，随后 `_apply_ranges()` 把 `0` 抬到 `range`
下界——于是 `ARKRTOS_SHELL_AUTH_TRIES`（`range 1 100`、`default 5`）在关档树里生成
`1`，`-D...=1` 覆盖父开关后**失败容忍次数悄悄变成 1**，而文档与 `arkrtos_features.h`
的缺省都写 5。现在改为：未激活的 `int` / `hex` 取它自己的第一条满足条件的 `default`，
再走同一套 `range` 钳制（`tools/kconfig/kconfig.py` 的 `_compute()`）。当前树里
只有 `ARKRTOS_SHELL_AUTH_TRIES` 受影响，其余 108 个符号的生成值一个字节没变。

判据：改完重新生成 `--list` 后 `ARKRTOS_SHELL_AUTH_TRIES` 应为 `5`，并且
`git diff kernelsrc/include/arkrtos_autoconf.h` 只有新增符号那几行。

## 5. 依赖关系

功能之间的硬约束写在 Kconfig 里（`depends on`），和 C 侧 `arkrtos_features.h` 的
`#error` 是同一套规则的两种表达，谁先触发都能挡住错误组合：

| 打开 | 必须已有 |
|---|---|
| `ARKRTOS_USE_FS` | `ARKRTOS_USE_BLK` |
| `ARKRTOS_USE_VFS` | `ARKRTOS_USE_BLK` |
| `ARKRTOS_USE_VFS_LFS` | `ARKRTOS_USE_VFS` && `ARKRTOS_USE_FS` |
| `ARKRTOS_USE_MINIAPP` | `ARKRTOS_USE_FS` |
| `ARKRTOS_USE_LWIP` | `ARKRTOS_USE_MQ` |

在 menuconfig 里把依赖不满足的项置 `y`，会被明确拒绝（`REFUSED`），而不是悄悄
生成一个编不过的配置。

### 5.1 `ARKRTOS_USE_PAGING` 不在上面这张表里（不是漏了）

`ARKRTOS_USE_PAGING` 选哪个隔离后端（详见
[功能开关](功能开关.md) §「两种隔离后端」与
[内存保护与App越权验证](内存保护与App越权验证.md) §7）。它写不出 `depends on`
的原因很具体：它依赖的**不是一个 Kconfig 符号**，而是两样 Kconfig 管不到的东西 ——

* `ARKRTOS_USE_PRIV`：板卡能力（§8），不在 Kconfig 里；
* `ARKRTOS_ARCH_HAS_PAGING_HW`：这颗核有没有 TLB/页表的**硬件事实位**
  （`kernelsrc/include/arkrtos_arch.h`，per-core）。

所以它的合法组合由 C 侧 `arkrtos_config.h` 的三条 `#error` 兜住：无 TLB 却要分页 /
与 `ARKRTOS_USE_MPU` 同开 / 分页但无特权级。都是硬报错，没有自动降级。
`tools/paging_gate.py` 把这四条（默认档为 0 + 三条拒绝）变成可复跑的门禁，
`tools/ci_gate.py` 的第 36 项就是它；第 37 项是 `tools/elf_gate.py`（ELF64 可执行
文件装载开关的同一套拨法，见 [MMU进程模型与ELF装载](MMU进程模型与ELF装载.md)）；
第 38 项是 `tools/modld_gate.py`（VxWorks 式可下载模块，见
[MMU平台可下载模块-VxWorks式](MMU平台可下载模块-VxWorks式.md)）；第 39 项是
`tools/payload_sign_gate.py`（`ARKRTOS_USE_EXEC_SIGN`：ELF 与可载模块的尾部
tag 签名门，含内核 MAC 与 Python 实现的逐字节对拍、开档/关档符号探针，
见 [MMU进程模型与ELF装载](MMU进程模型与ELF装载.md) §5.3）；第 40 项是
`tools/stack_guard_gate.py`（`ARKRTOS_USE_STACK_GUARD`：栈底守卫字，判据是读
`stack_bottom[0]` 而不是比 PSP，落点在调度切换与 LA64/RV32 的 C trap 入口，
关档零符号，见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.15）。

再往后有一个**不新增 ci_gate 项**的开关：`ARKRTOS_USE_EXIT_CODE`（U-8 任务退出码
通道，缺省 n，只有 `board/qemu_loongarch64` 开 1）。它的门禁挂在已有的
`tools/elf_gate.py` 里（F pin，带变异自检），理由是这条通道横跨
`svc_abi.h` / `arkrtos_task.c` / `arkrtos_elf.c` / shell / `oslib` 五处，
拆成独立 gate 会把同一份「八处必须同时存在」的断言写两遍。见
[QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.20。

同样不新增 ci_gate 项的是 `ARKRTOS_USE_PAGING_FRAMES`（U-3 第一阶 4 KB 页帧池，
缺省 n，只有 `board/qemu_loongarch64` 开 1）。它在 Kconfig 里是
`depends on ARKRTOS_USE_PAGING` 的 bool，但真正的合法性（`ARKRTOS_USE_PAGING == 1`、
板级必须给 `ARKRTOS_QEMU_FRAME_BASE` / `ARKRTOS_QEMU_FRAME_COUNT`、基址 8 MB 对齐、
帧数 1..2048）由 port 里的四条 `#error` 兜住。门禁挂在已有的 `tools/paging_gate.py`
的 **R pin**（带两条变异自检），因为这几项横跨 features / Kconfig / 板级 / port / hal /
mpu / paging.c / shell 七处，「缺一处就静默不生效」正是要用 pin 抓的东西。
见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.21。

`ARKRTOS_USE_PAGING_PAGES`（U-3 第二阶 页级 App 窗口，缺省 n，只有
`board/qemu_loongarch64` 开 1）同样是 `depends on ARKRTOS_USE_PAGING` **再加**
`depends on ARKRTOS_USE_PAGING_FRAMES` 的 bool —— 窗口要按页铺，帧只能从池里来，
两样缺一个就编不过（port 里有两条对应 `#error`，还有一条「窗口尺寸必须是 8 KB 倍数」）。
它改的是**窗口的映射方式**（2 MB 一条 PS=20 → 256 条 PS=12，帧来自池、切换逐页
`invtlb`），不改装载时机：仍是 eager（装载时整块铺满）；帧的回收见 §5.24 `pmap rel` 那条线。门禁挂在同一个 `tools/paging_gate.py`
的 **S pin**（带两条变异自检），断言覆盖开关三处、窗口几何、组合守卫、`-3`/`-2`
两条拒绝码、末页偶页口径、两条 UART 固定 way、**PS=20 老路径仍在**，以及
hal / mpu.h / paging.c / shell 的 `window_va` 转发链。
见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.22。

`ARKRTOS_USE_PAGING_DEMAND`（U-3 第三阶 / U-5 按需缺页，缺省 n，**板级也缺省 0**）
是**唯一一个不靠板级、只靠命令行 `EXTRA_CFLAGS` 出镜像**的开关：它要改
`arkrtos_context.S` 里 refill 入口的代码形状（是否保存全部 GPR），而基线构建
必须逐字节不变，所以按需档单独一个 `BUILD` 目录：

```bash
make -f example/qemu_loongarch64/Makefile BUILD=build/qemu_la64_demand \
     EXTRA_CFLAGS=-DARKRTOS_USE_PAGING_DEMAND=1 -j8
```

它在 Kconfig 里是 `depends on ARKRTOS_USE_PAGING` **再加**
`depends on ARKRTOS_USE_PAGING_PAGES` 的 bool（按需改的是「什么时候装那 256 条
条目」，没有页级窗口就没有落点），合法性另由 port 的两条 `#error` 兜住
（`=1 requires ARKRTOS_USE_PAGING_PAGES=1` 与 `=1 requires ARKRTOS_USE_PRIV=1`）。
门禁挂在 `tools/paging_gate.py` 的 **T pin**（两条变异自检 + **真编译**：C 侧
`-fsyntax-only`、`.S` 侧真汇编成 `.o`）。注意 `EXTRA_CFLAGS` 同时进 `CFLAGS` 与
`ASFLAGS`：`.S` 走 cpp，必须看得见板级宏才能按开关选分支；这条 `-include` 本身
不改默认档任何一个字节（固定 `SOURCE_DATE_EPOCH` 后比 `--strip-debug` 镜像，
哈希与改动前相同）。见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.23。

再往后还有一项**不对应任何开关**的回归门禁，挂在检查表**末尾**（因此不改动上面
那些「第 N 项」的编号）：`tools/icount_stack_gate.py`（`ci_gate` 的
`icount-stack` 项）。它守的是 LA64 十档镜像里 lwIP tcpip 线程的栈预算——判据
一半在源码（8 KB 那条 `#if` 必须同时含 `ARKRTOS_USE_NET_VIRTIO` 与
`ARKRTOS_USE_LINUX_SOCKET`），一半在运行（`-icount shift=5` 纯跑不许出现
`[Ark RTOS] FATAL`、`[fork] PASS` 之后还要继续跑）。根因与取证纪律见
[已知限制](已知限制.md) 第一节第一行。

## 6. 数量限制

原先散在头文件里写死的上限（任务表、同步对象表、队列、定时器、设备表、socket、
文件描述符、pthread key、目录项名长……）现在都成了 Kconfig 符号。

迁移原则是**零行为变化**：Kconfig 只提供默认值，C 侧保留同一份默认值并加
`#ifndef` 守卫。也就是说——

* 不跑 Kconfig 时，行为和过去完全一致；
* 想改上限时，改 defconfig 或命令行 `-D`，两边都能生效。

F427 内核在接入前后 `Code=172734` 一模一样，就是这个原则的实测证据。

## 7. 与 `arkrtos_features.h` 的关系

`arkrtos_features.h` 仍是代码里 `#if ARKRTOS_USE_XXX` 的落脚点；Kconfig 负责
**决定**这些宏取什么值，并保证取值之间处于合法组合。两者职责不重叠。

这条分工要求「features.h 里的每个开关都必须在 Kconfig 里有一条 `config`」——否则
它在 `menuconfig` 里看不到、也没法从 defconfig 改。早期有几个开关漏在 features.h
单独存在（`ARKRTOS_USE_LWIP / _MEMPOOL / _PROCFS / _SOFTBUS / _UTEST`、
`ARKRTOS_HW_SAFE` 与两个 MiniApp 旋钮），现已全部补入 Kconfig，与 features.h 的
`#ifndef` 默认值逐一对齐；`tools/ci_gate.py` 的 `features-switches` 检查会盯住这条
约束，漏一个就红。

补齐后 F427 内核重新编译，`Code=211002 RO-data=17378 RW-data=888 ZI-data=116316`
与补齐前逐字节相同——宏值本来就一样，Kconfig 只是让它们**可被菜单配置**。

## 8. 工程宏清零：Kconfig 是唯一取值来源（2026-11-14）

在此之前，`arkrtos_autoconf.h` 的 `#ifndef` 意味着**命令行 `-D` 永远赢**：
Keil 的 `Options → C/C++ → Define` 里写死的 `ARKRTOS_USE_LWIP=1` 等，Kconfig 里
改成 `n` 也关不掉（实测裁最小档时死在
`#error "ARKRTOS_USE_LWIP=1 requires ARKRTOS_USE_MQ=1"`）。这一轮把工程宏清零，
并把「每次构建的旋钮」也接到 Kconfig 上：

| 工程 | 以前的工程宏 | 现在 |
|---|---|---|
| F427 Keil | `ARKRTOS_USE_LWIP=1` `_SOFTBUS=1` `_HW_SAFE=1` `_RTSTAT=1` `_SECCHECK=1` `ARKRTOS_USE_FPU=1` | `<Define>` 只剩 `USE_HAL_DRIVER,STM32F427xx,ARKRTOS_BOARD_CONFIG="…"`；那 5 个功能开关写进 `config/arkrtos_defconfig` |
| F401 Keil | 同上 + `ARKRTOS_USE_FPU=1` | `<Define>` 只剩三项；共享头（= F427 配置）里多开的 5 项由 `board/stm32f401/arkrtos_board_config.h` 的 `#undef` + `#define 0` 关掉 |
| H743 GCC | `-DARKRTOS_USE_ARKVIM=1` `-DARKRTOS_USE_SDRAM=1` 等一串 | `DEFS` 里不再有 `-DARKRTOS_USE_*`；`make USE_ARKVIM=0` 变成**旋钮**，写进 per-build defconfig |
| F427 GCC | `-DARKRTOS_USE_LWIP=1` `-DARKRTOS_USE_SOFTBUS=1` `-DARKRTOS_USE_HW_SAFE=1` | 同上，只留 `-DUSE_HAL_DRIVER -DSTM32F427xx -DARKRTOS_USE_FPU=1 -DARKRTOS_BOARD_CONFIG=…` |

仍然保留为 `-D` 的四类，**都不是 Ark 内核功能开关**，不要往 Kconfig 里搬：

* `ARKRTOS_USE_FPU` / `ARKRTOS_USE_MPU` / `ARKRTOS_USE_PRIV`：板卡能力，
  根 `Kconfig` 明写「Board capability is NOT here」；且上下文切换 `.s` 走
  gcc/armasm 预处理，根本不经过板级头。
  **`ARKRTOS_USE_PAGING` 不在此列**：它虽然与 `ARKRTOS_USE_MPU` 成对，描述的却
  不是硬件有没有这块部件，而是「本次构建选哪个隔离后端」——纯软件取舍，所以它
  是 Kconfig 符号（`config/kconfig/Kconfig.features`，`default n`，落到
  `arkrtos_autoconf.h` 里是 `#define ARKRTOS_USE_PAGING 0`）。两个符号一个管
  能力、一个管取舍，不要因为名字像就归到同一层；
* `ARKRTOS_BOARD_CONFIG`：它本身就是「用哪个板级头」的选择器，鸡生蛋；
* `MDK_TRACE_*` / `LFS_NO_*` / `ARK_BUS_*` / `ARKVIM_*` / `ARKC_*` / `ARK_RAMFS_*`：
  上游组件自己的编译期预算，不属于内核菜单；
* `USE_HAL_DRIVER` / `STM32F4xx`：芯片厂 SDK 的约定。

### 8.1 GCC 侧：per-build 头遮蔽共享头

GCC 工程要保住 `make USE_ARKVIM=0` 这种「每次调用一个值」的用法，又不能让
`-D` 压过 Kconfig，做法是**每次构建生成一份头，并用 `-I` 放在最前面**：

```
make
  ├─ 生成 build/kconfig/<board>_defconfig  = config/<board>_defconfig + 本次旋钮
  ├─ 生成 build/kconfig/arkrtos_autoconf.h （genconfig.py，--kconfig $(ROOT)/Kconfig）
  └─ INCS 首位 -Ibuild/kconfig  ⇒  #include <arkrtos_autoconf.h> 命中它
```

三个配套细节，缺一个就会「看起来接上了、其实没生效」：

1. **`.DEFAULT_GOAL := all` 必须显式写**。Makefile 里一旦出现「生成 defconfig」这种
   规则，make 会把第一个目标当默认目标，`make` 就只生成 defconfig 然后退出：
   产物时间戳不动、`exit 0`、什么也没编。
2. **`cmp` 保护 mtime**：defconfig 的配方每次都跑（靠 `FORCE`），但内容没变时不
   覆盖文件，否则每次 `make` 都触发全量重编。
3. **`--kconfig $(ROOT)/Kconfig` 必须显式给**：默认取 cwd 下的 `Kconfig`，在
   `example/.../GCC` 里跑会报 `Kconfig not found: Kconfig`。

副作用是好的：改旋钮 ⇒ 生成头内容变 ⇒ `-MMD` 依赖失配 ⇒ 自动重编，
不再需要「切开关必须 `make clean`」。

### 8.2 五个 defconfig 的定位（不要写错地方）

| 文件 | 谁在用 | 语义 |
|---|---|---|
| `config/arkrtos_defconfig` | **入库共享头** `kernelsrc/include/arkrtos_autoconf.h` 的来源；F427 / F401 Keil 工程 | 默认档 = F427 例程配置（LWIP / SOFTBUS / HW_SAFE / RTSTAT / SECCHECK / SHELL / UTEST 全开） |
| `config/stm32h743_defconfig` | H743 GCC（首行 `KCFG_BASE`） | H743 例程实证配置：关 LWIP / SOFTBUS / RTSTAT / SECCHECK 等 |
| `config/stm32f427_gcc_defconfig` | F427 GCC（首行 `KCFG_BASE`） | 与共享 defconfig 只差 `RTSTAT=n` `SECCHECK=n` 两行——历史事实 + Flash 99.1% |
| `config/minimal_defconfig` | 手工 `--defconfig` | 每个选配都关（含 `ARKRTOS_USE_UTEST=n`） |
| `config/minimal_noshell_defconfig` | 手工 `--defconfig` | 上一档 + `ARKRTOS_USE_SHELL=n` |

**板级差异不写进这些文件**：板卡用 `board/<chip>/arkrtos_board_config.h` 的
`#undef` + `#define 0` 表达，经 `arkrtos_config.h:21` 的
`#include ARKRTOS_BOARD_CONFIG` 先于 autoconf 生效 ⇒ 板级值赢。

### 8.3 门禁侧要跟着改（否则门禁假红/假绿）

共享头按 F427 的真值打开了 lwIP 与软总线之后，**只拿 `kernelsrc/include`
去 armclang `-fsyntax-only` 的门禁会立刻编不过**：

```
kernelsrc/include/arkrtos_softbus.h:55: fatal error: 'ark_bus.h' file not found
example/stm32f427/.../main.c:49: fatal error: 'lwip_port.h' file not found
```

这不是被测代码坏了，是门禁没有镜像工程环境。F427 工程还靠两样东西才能把
这两个选配编起来：

1. 头文件搜索路径：`kernelsrc/components/lwip/port`、
   `kernelsrc/components/lwip/src/include`、
   `kernelsrc/components/ark_softbus/include`；
2. 软总线 MCU 档位宏 `-DARK_BUS_*`（写在 uvprojx 的 `MiscControls` 里，
   `arkrtos_softbus.h` 的 `#error` 就是拿它们当闸门）。

`tools/arkrtos_f427_env.py` 是这份环境的**唯一副本**，四道 ON 档门禁
（`tickless_host_gate` / `rtstat_syntax_gate` / `seccheck_syntax_gate` /
`swap_syntax_gate`）都从它取。改 uvprojx 的 `IncludePath` / `MiscControls`
或改软总线档位时，只改这一个文件，四道门禁一起跟上——别只改门禁里的
`INCLUDES`，那样下次换档位又会红。

养这条约束的收益是门禁变真了：改共享头里任何一个开关的默认值，先在这里
撞一次，而不是等上板才发现「工程里还挂着一条 `-D` 把值压回去了」。


## 9. 板级层：MMU 档生成板级头，MCU + MDK 档保持手写（2026-11-19）

前面八节讲的都是"编什么"。**"这块板有什么"** 一直到 2026-11-19 都还是
`board/<chip>/arkrtos_board_config.h` 里手写的一堆 `#define`：几何、时钟、
分页窗口、能力开关混在一起，改一个地址既要改头文件、又要在文档里对一遍，
两边不同步没有任何东西会红。

带 MMU 的那一档现在按真项目的样子做：**菜单 + defconfig + 生成物 + 门禁**。
MCU + MDK 那一档**故意不跟**，理由写在 §9.3。

### 9.1 三个来源，一个产物

| 角色 | 文件 | 谁读 |
|---|---|---|
| 这块板**有什么** | `config/kconfig/board/Kconfig.<board>` | `menuconfig`、`genboard.py` |
| 这次构建要**什么值** | `config/<board>_defconfig` | `genboard.py` |
| 内核功能开关的**取值** | 顶层 `Kconfig`（`config/kconfig/Kconfig.*`） | `genboard.py`（与 `genconfig.py` 同一棵树） |
| 产物 | `board/<board>/arkrtos_board_config.h` | 编译器（`-DARKRTOS_BOARD_CONFIG=...`） |

生成器是 `tools/kconfig/genboard.py`：

```
py -3 tools/kconfig/genboard.py --board qemu_loongarch64        # 生成
py -3 tools/kconfig/genboard.py --board qemu_loongarch64 --check # 校验
```

板级片段**不从顶层 `Kconfig` source 进来**。顶层树只有一个产物
`arkrtos_autoconf.h`，它是所有板（含 Keil 的 MCU 工程）共享的；把
`CHIP_FLASH_BASE` 这种 QEMU 几何塞进去，等于给 STM32F427 编进一份
LoongArch 的地址。所以 `genboard.py` 在内存里把两棵树合起来用：板级符号来自
`config/kconfig/board/`，功能符号来自顶层树，合并前先断言两边没有同名符号。

### 9.2 生成器自己会拒绝的两种情形

生成物在没有生成器的时候也必须能编（仓库里入库了一份），所以"看起来对了"
很容易：值被 `depends on` 悄悄吃掉、或者 `defconfig` 里的名字根本没人声明。
两种情况在 `genboard.py` 里都是硬失败，不是警告：

1. **`defconfig` 请求的值必须原样活到解析结果**。逐条比对 `user` 与
   `values`，不一致就打印「defconfig asks X, Kconfig resolved Y」并退出 1。
   没有这一条，一个 `depends on` 写错就会让板上少一项能力，而生成的头上
   只是少了几个 `1`。
2. **渲染器要的每个符号必须存在**。名字拼错、或者板级片段漏了一个
   `config`，报的是符号名，不是一句 KeyError。

`tools/ci_gate.py` 的 `board-config-generated` 项就是拿 `--check` 跑的：
手改生成物、或者改了 `defconfig` 忘了重新生成，都在门禁里红。

### 9.3 MCU + MDK 档是**降级档**，不是欠账

`board/stm32f401` / `stm32f427` / `stm32h743` / 两块 QEMU MCU 板继续用手写
`arkrtos_board_config.h`，理由是实的：

* uVision 直接读这个头（`<Define>` 里的 `ARKRTOS_BOARD_CONFIG`），中间再加
  一层生成物等于每次改配置都要先跑 Python，且 Keil 侧没有 make 依赖；
* MCU 侧的能力集合由芯片钉死（FPU/MPU/PRIV/时钟），改动的频率远低于
  MMU 档的窗口与帧池几何；
* 手写头里的长注释是 bring-up 的标定记录（"InitVal=2,000,000 时 10 s 内
  125 次中断"这类），生成器给不出同等密度的上下文。

代价写在明处：**这两档不存在"改了一处另一处会红"的保护**，只有 §8.3 那套
"门禁镜像工程环境"在兜底。

### 9.4 当前覆盖范围

| 板 | 档 | 板级头 |
|---|---|---|
| `qemu_loongarch64` | MMU（LA64，页表 + PLV3） | **生成**（`Kconfig.qemu_loongarch64` + `qemu_loongarch64_defconfig`） |
| `qemu_loongarch32` | MCU 档（PLV0、无分页；LA32 无带 MMU 的芯片），已在自建 `qemu-system-loongarch32` 上实跑；Kconfig 仍未生成，仍是**手写档** | 手写（降级档） |
| `stm32f401` / `stm32f427` / `stm32h743` | MCU + MPU / MDK | 手写（降级档） |
| `qemu_riscv32` / `qemu_mps2_an386` | QEMU MCU | 手写（降级档） |

新增一块 MMU 档的板，就是加两个文件（`Kconfig.<board>` 与
`<board>_defconfig`）再跑一次 `--board <board>`；门禁的板列表是从
`config/kconfig/board/` 目录扫出来的，不需要再改代码。
