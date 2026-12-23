# T109：arkvm / crypto / net-virtio / icount-stack 四项失败门禁根因归因与修复（选型与判据，起批前冻结）

日期：2026-12-23　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「继续开新批：把那 4 项失败门禁（arkvm/crypto/net-virtio/icount-stack）的根因查清，看到底是 WIP 没做完还是真有回归」：用**干净 worktree**（不带用户的 17 个 WIP 改动）+ 板级开关对照，把四项门禁的失败归到同一根因——

**四项全部不是 WIP，是 T107（`a57a6a6`）在 qemu_loongarch64 板级默认打开 `ARKRTOS_USE_LASX` 后陷阱帧 1040→2080 字节的已提交栈预算回归**：T107 只把 `example/qemu_loongarch64/main.c` 的夹具任务栈 512→1024 字，漏了三处栈预算——

1. **arkvm / crypto**：VM 宿主任务 `ARKRTOS_ARKVM_STACK_BYTES` 3072 B（task 16）被 LASX 帧踩栈底，串口见 `[STK] task 16: stack bottom flag overwritten` → VM 实例槽位不释放 → `[VM] all 1 instances busy` → 两条门禁同时失败（arkvm 缺 `[event] wait=0 bits=1`；crypto 封装件没有 guest 输出）。
2. **icount-stack**：socket 服务任务 arkrtos_net_task（task 17，`ARKRTOS_NET_TASK_STACK_WORDS` 1024 字 = 4 KB）被踩栈底 → `[STK] task 17` → 缺 `[fork] PASS`。
3. **net-virtio**：网卡演示任务 net_demo（task 16，`NET_DEMO_STACK` 512u = 2 KB）被踩栈底 → `[STK] task 16` → qemu-run / pcap / no-nic 三条判据全挂。

干净 T104（`93d9e92`）worktree 四项全绿；干净 HEAD（`c51a896`）worktree 四项全红；HEAD + `-DARKRTOS_USE_LASX=0` 对照下 arkvm、icount-stack、net-virtio 全部复绿。本批修法按 T107 的翻倍口径把三处栈预算翻倍：`ARKRTOS_ARKVM_STACK_BYTES` 3072→6144、`ARKRTOS_NET_TASK_STACK_WORDS` 1024→2048 字、`NET_DEMO_STACK` 512→1024 字；数据链是 Kconfig default + `config/arkrtos_defconfig` + `genconfig.py` 重生成 `kernelsrc/include/arkrtos_autoconf.h` + 两处 fallback 宏同步 + `example/qemu_loongarch64/net_demo.c`。已在干净 worktree 预演这 7 文件改动，四项门禁全部转绿。先冻结本判据推 gitee，再回主工作区实现与回填。

## 1. 选型

### 1.1 逐条选型依据

- **定因方法（只读，不动用户 WIP）**：`git worktree add --detach` 建两个干净工作树：T104 基线（`93d9e92`）与 HEAD（`c51a896`），各自逐条串行跑四项门禁：

  | 工作树 | `tools/arkvm_gate.py` | `tools/crypto_gate.py` | `tools/net_virtio_gate.py` | `tools/icount_stack_gate.py` |
  |---|---|---|---|---|
  | T104 `93d9e92` | `ARKVM-GATE OK` | `CRYPTO-GATE OK` | `NET-VIRTIO-GATE OK: 10 项全过` | `ICOUNT-STACK-GATE OK`（10/10，tcpip 读数 used=1416，17%） |
  | HEAD `c51a896` | FAIL：缺 `[event] wait=0 bits=1`；串口 `[STK] task 16` + `[VM] all 1 instances busy` | FAIL：封装件没跑出 guest 输出（`hello, ark_vm`）；`[STK] task 16` + `[VM] all 1 instances busy` | FAIL 3 项：qemu-run（缺三条 reply / 3/3 ok / stats / done）、pcap、no-nic（send failed 序列空） | FAIL 1 项：qemu-shift5 缺 `[fork] PASS`；非演示任务 task 17 栈底被踩（9/10） |
  | HEAD + `-DARKRTOS_USE_LASX=0` | `ARKVM-GATE OK` | （同 task 16 同因，未单独复跑；arkvm 已证即复绿） | `NET-VIRTIO-GATE OK: 10 项全过` | `ICOUNT-STACK-GATE OK`（10/10，tcpip 读数 used=3292，40%） |

  T104 与 HEAD 之间在生产代码上唯一相关的差别就是 T107 的 LASX 默认开（帧长 1040→2080）；开关对照（LASX=0）把三项门禁直接拉回绿 → 归因成立。另：`-DARKRTOS_USE_LSX=0 -DARKRTOS_USE_LASX=0` 组合在 HEAD 上跑 arkvm 落 `ecode=16`，是未 clean 的旧 `-mlsx` 夹具 ELF 残留导致的**假红**（make 不跟踪 `EXTRA_CFLAGS` 变化），不作为证据。
- **task 身份定位**：用十档构建（命令行传 `EXTRA_CFLAGS`，ELF 6161120 B）的符号表把串口任务号映射回入口地址：task 17 entry `0x266af0` = `arkrtos_net_task`（`kernelsrc/src/arkrtos_net.c`，prio 14，`ARKRTOS_NET_TASK_STACK_WORDS` 1024 字 = 4 KB）；task 16 = VM 宿主任务（`kernelsrc/components/arkvm/arkrtos_arkvm.c`，`ARKRTOS_ARKVM_STACK_BYTES` 3072 B）；net 档自报 `[boot] net task=16`（`example/qemu_loongarch64/net_demo.c` 的 `NET_DEMO_STACK` 512u = 2 KB），另有 `[STK] task 19`（prio 8 entry `0x29b910`，身份未最终确认，疑 lwIP/tcpip 侧任务）作为同因旁证记录；tcpip 任务 task 12 total=8192，门禁判据是 used < 90%。
- **三条失败链的串口证据**：HEAD 干净 worktree 上 `net_virtio_gate.py --keep` 的网卡档串口在 `[STK] task 16` / `[STK] task 19` 后落 `FATAL: estat=d0000 ecode=0x0000000d era=0 badv=0 badi=0` halt，qemu-run/pcap 全缺；无网卡档同样出现 `[STK] task 16` 后 send failed 序列为空；arkvm/crypto 的串口在 `[STK] task 16` 后 `[VM] all 1 instances busy`。
- **修复选型（翻倍口径，与 T107 对 main.c 的 512→1024 同口径）**：
  - `config/kconfig/Kconfig.features`：`config ARKRTOS_ARKVM_STACK_BYTES` default `3072` → `6144`（range 1024 16384 不变）；
  - `config/kconfig/Kconfig.net`：`config ARKRTOS_NET_TASK_STACK_WORDS` default `1024` → `2048`（range 128 4096 不变）；
  - `config/arkrtos_defconfig`：`ARKRTOS_NET_TASK_STACK_WORDS=1024` → `2048`；
  - 运行 `tools/kconfig/genconfig.py --defconfig config/arkrtos_defconfig --out kernelsrc/include/arkrtos_autoconf.h` 重生成 autoconf（只变两行 `(3072)`→`(6144)`、`(1024)`→`(2048)`；不手改 autoconf，避免 config-generated 门禁判 stale）；
  - `kernelsrc/include/arkrtos_net.h` fallback `#define ARKRTOS_NET_TASK_STACK_WORDS (1024u)` → `(2048u)`；
  - `kernelsrc/components/arkvm/arkrtos_arkvm.c` fallback `#define ARKRTOS_ARKVM_STACK_BYTES 3072u` → `6144u`；
  - `example/qemu_loongarch64/net_demo.c`：`NET_DEMO_STACK 512u` → `1024u`（注释写明 LASX 帧 2080 B 下 2 KB 不够）。
  - 不改其它板 defconfig：stm32/minimal 等显式 `NET_TASK_STACK_WORDS=384` 不受影响；`example/qemu_mps2_an386/Makefile` 的 `ARKVM_STACK_BYTES ?= 3072` 是命令行 `-D`，覆盖 autoconf，不受影响。
- **预演对照（只在干净 worktree，可丢弃）**：把上述 7 文件改动施加到 HEAD 干净 worktree 后串行跑四项门禁，全部通过：`ARKVM-GATE OK`、`CRYPTO-GATE OK`、`NET-VIRTIO-GATE OK: 10 项全过`、`ICOUNT-STACK-GATE OK`（10 passed, 0 failed；见 §4.2）。该 7 文件均不在用户 17 个 WIP 列表中。

### 1.2 诚实边界

1. **只改本批列出的文件**：`config/kconfig/Kconfig.features`、`config/kconfig/Kconfig.net`、`config/arkrtos_defconfig`、`kernelsrc/include/arkrtos_autoconf.h`、`kernelsrc/include/arkrtos_net.h`、`kernelsrc/components/arkvm/arkrtos_arkvm.c`、`example/qemu_loongarch64/net_demo.c`（7 文件，均非用户 WIP），以及本判据文档、`docs/README.md`/`docs/README.en.md`、`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md`（blob 法，diff 保持 `2 2`）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF），可选同步 `docs/ark_vm虚拟化应用接入.md`/`.en.md` 参数表默认值 3072→6144（示例日志里的历史读数不改）；不碰用户 17 个 WIP 文件与未跟踪 WIP。
2. **不修其它同因小栈点**：`kernelsrc/src/arkrtos_rt.c`（RT_HELPER_STACK_WORDS 256u）、`kernelsrc/components/lwip/port/lwip_netif_link.c`（s_stack[512]）、`kernelsrc/components/lwip/port/lwip_port.c`（g_lwip_task_stack socket 档 1024 字 / 其余 256 字）、`kernelsrc/src/arkrtos_utest_cases.c`（PI_CHAIN_STACK_WORDS 512u）、`kernelsrc/src/arkrtos_modld.c`（MOD_TASK_STACK_WORDS 1024u）、`arkrtos_irq.c`/`arkrtos_timer.c`/`arkrtos_installer.c`/`arkrtos_smp_sched.c`（TRAP_STACK 4096）仅记录为同因风险点，本批不动，不声称已排清。
3. **不改变 T107 的板级默认**：qemu_loongarch64 板级仍默认 `ARKRTOS_USE_LASX=1`；`-DARKRTOS_USE_LASX=0` 只作归因证据，不把门禁改成关 LASX 或改回默认 0。
4. **crypto 门禁不单独改**：与 arkvm 同 task 16 同因，门禁脚本保持原样（独立 build 目录 `build/qemu_loongarch64_crypto`）。
5. **不改 `tools/icount_stack_gate.py` 的源码 pin**：`stack-value-pair` 判的是 `sys_arch.c` 的 lwIP 线程栈取值 2048/512，与本批改的任务栈宏不同，保持不动；`tools/net_virtio_gate.py`、`tools/arkvm_gate.py`、`tools/crypto_gate.py` 均不改。
6. **不自行跑全量门禁与覆盖率**：不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`；不自行跑全量 `ci_gate` / 13 档覆盖率并集（须用户明确确认）；只跑局部四项门禁与必要的编码/换行/索引检查。
7. **不改以前冻结文档的 §2 判据数值**：T107/T108 的 §2 原文不动；本批不订正它们。
8. **QEMU 只证明到 L2**：读数来自 QEMU LA64 虚拟板，不声称真机。
9. **不含本机路径**：新增/修改的文档不写本机绝对路径、工具链路径、探针路径；逐文件 `git add`，绝不 `git add .`/`git add -A`，只推 `origin master`。
10. **文档格式**：README/欠账盘点/已知限制 LF，`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；中文页与英文页同步；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **对照证据口径（归因成立）**：T104 `93d9e92` 干净工作树四项门禁全绿（`ARKVM-GATE OK` / `CRYPTO-GATE OK` / `NET-VIRTIO-GATE OK: 10 项全过` / `ICOUNT-STACK-GATE OK`，tcpip 读数 used=1416，17%）；HEAD `c51a896` 干净工作树四项全红，失败形态为 arkvm 缺 `[event] wait=0 bits=1` + `[STK] task 16` + `[VM] all 1 instances busy`、crypto 封装件无 guest 输出 + `[STK] task 16`、net-virtio 3 项不成立（qemu-run / pcap / no-nic）、icount-stack 9 passed, 1 failed（缺 `[fork] PASS`，非演示任务 task 17 栈底被踩）；HEAD + `-DARKRTOS_USE_LASX=0` 对照下 `ARKVM-GATE OK`、`NET-VIRTIO-GATE OK: 10 项全过`、`ICOUNT-STACK-GATE OK`（tcpip 读数 used=3292，40%）。
2. **栈数值（正向，数值冻结）**：
   - `config/kconfig/Kconfig.features` 的 `ARKRTOS_ARKVM_STACK_BYTES` default = **6144**（range 1024 16384 不变）；
   - `config/kconfig/Kconfig.net` 的 `ARKRTOS_NET_TASK_STACK_WORDS` default = **2048**（range 128 4096 不变）；
   - `config/arkrtos_defconfig` 的 `ARKRTOS_NET_TASK_STACK_WORDS=` **2048**；
   - `kernelsrc/include/arkrtos_autoconf.h` 由 `genconfig.py` 重生成，含 `(6144)` 与 `(2048)`（不手改；与 Kconfig/defconfig 一致，config-generated 检查通过）；
   - `kernelsrc/include/arkrtos_net.h` fallback `(2048u)`；`kernelsrc/components/arkvm/arkrtos_arkvm.c` fallback `6144u`；
   - `example/qemu_loongarch64/net_demo.c` 的 `NET_DEMO_STACK` = **1024u**。
3. **四项门禁正向（数值冻结）**：
   - `python tools/arkvm_gate.py --target loongarch64`（以及全 4 档）输出 **`ARKVM-GATE OK`**（loongarch64 第 1 次启动 PASS，日志变异自检 7/7 抓到）；
   - `python tools/crypto_gate.py` 输出 **`CRYPTO-GATE OK`**（宿主用例 2 项 PASS、python selftest 12 checks 0 fails、跨语言对拍 PASS、关档自证 PASS、QEMU 端到端 PASS、日志变异自检 5/5 抓到）；
   - `python tools/net_virtio_gate.py` 输出 **`NET-VIRTIO-GATE OK: 10 项全过`**（qemu-run 六类读数、pcap 9 帧、no-nic 三次 send failed/0-3 FAIL、self-check 10 种坏样本全判红、restore 复位默认档）；
   - `python tools/icount_stack_gate.py` 输出 **`ICOUNT-STACK-GATE OK`**、`10 passed, 0 failed`（源码 pin 4 项、解析器自检、十档构建 6161120 B、qemu-shift5 无 FATAL 且 `[fork] PASS`、stack check ok、`tcpip-stack-headroom` task 12 total=8192 且 used < 90%、restore-default-build）；
   - 四项构建均 0 Warning。
4. **反假绿**：
   - 不得通过把 `ARKRTOS_USE_LASX` 改回 0、或让门禁额外传 `-DARKRTOS_USE_LASX=0` 来换绿（LASX=0 只作对照证据）；
   - 四个门禁脚本与它们的自检/源码 pin 原样保留，不自删判据；
   - 不手改 `arkrtos_autoconf.h`（必须经 `genconfig.py` 重生成），不跳过 config-generated 校验；
   - 不得改 `tools/coverage_gate.py` / `tools/coverage_baseline.json` / `--update`，不得用局部门禁冒充全量 `ci_gate`；
   - 失败/间歇如实记录（逐次复跑结果都写进 §4），不挑绿的一次写。
5. **文档一致性**：本判据 §4 回填；`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md`（blob 法，`git diff --numstat` 保持 `2 2`）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）、`docs/README.md`/`docs/README.en.md` 索引同步；`docs/ark_vm虚拟化应用接入.md`/`.en.md` 参数表默认值同步 3072→6144（示例日志历史读数不改）；`check_encoding_eol()`、`check_doc_index()` 通过。
6. **提交流程**：冻结提交只含 T109 判据文档 + 两个 README 索引；实现提交只含 7 个实现文件；回填提交只含 T109 §4 与各文档；均逐文件 `git add`，不 `git add .`，不碰用户 WIP，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`config/kconfig/Kconfig.features`、`config/kconfig/Kconfig.net`、`config/arkrtos_defconfig`、`kernelsrc/include/arkrtos_autoconf.h`（genconfig 重生成）、`kernelsrc/include/arkrtos_net.h`、`kernelsrc/components/arkvm/arkrtos_arkvm.c`、`example/qemu_loongarch64/net_demo.c`。
- 读数：四项门禁输出（`ARKVM-GATE OK` / `CRYPTO-GATE OK` / `NET-VIRTIO-GATE OK: 10 项全过` / `ICOUNT-STACK-GATE OK` + `tcpip-stack-headroom` 读数），0 Warning；对照证据（T104 / HEAD / HEAD+LASX=0）与 task 身份映射。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；路线图（CRLF）；`docs/README.md`/`docs/README.en.md` 索引；`docs/ark_vm虚拟化应用接入.md`/`.en.md` 参数表默认值。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现落点

- `config/kconfig/Kconfig.features`：`config ARKRTOS_ARKVM_STACK_BYTES` 的 `default 3072` → `default 6144`（range 1024 16384 不变）。
- `config/kconfig/Kconfig.net`：`config ARKRTOS_NET_TASK_STACK_WORDS` 的 `default 1024` → `default 2048`（range 128 4096 不变）。
- `config/arkrtos_defconfig`：`ARKRTOS_NET_TASK_STACK_WORDS=1024` → `ARKRTOS_NET_TASK_STACK_WORDS=2048`。
- `kernelsrc/include/arkrtos_autoconf.h`：经 `tools/kconfig/genconfig.py --defconfig config/arkrtos_defconfig --out kernelsrc/include/arkrtos_autoconf.h` 重生成（197 symbols），只变两行：`#define ARKRTOS_ARKVM_STACK_BYTES (3072)` → `(6144)`、`#define ARKRTOS_NET_TASK_STACK_WORDS (1024)` → `(2048)`；未手改。
- `kernelsrc/include/arkrtos_net.h`：fallback `#define ARKRTOS_NET_TASK_STACK_WORDS (1024u)` → `(2048u)`。
- `kernelsrc/components/arkvm/arkrtos_arkvm.c`：fallback `#define ARKRTOS_ARKVM_STACK_BYTES 3072u` → `6144u`。
- `example/qemu_loongarch64/net_demo.c`：`#define NET_DEMO_STACK 512u` → `1024u`（注释改为「4 KB 栈：LASX 陷阱帧 2080 B，2 KB 不够」）。
- 未改：qemu_loongarch64 板级默认 `ARKRTOS_USE_LASX=1`；四个门禁脚本（`tools/arkvm_gate.py`、`tools/crypto_gate.py`、`tools/net_virtio_gate.py`、`tools/icount_stack_gate.py`）与其中的源码 pin；`kernelsrc/components/lwip/port/sys_arch.c`；其它板 defconfig（stm32/minimal 显式 `NET_TASK_STACK_WORDS=384`、mps2 用命令行 `-D` 覆盖）；§1.2 第 2 条列出的其它同因小栈点；`tools/coverage_gate.py` / `tools/coverage_baseline.json`；用户 17 个 WIP 文件与未跟踪 WIP。
- 提交：冻结 `89da4ee`（T109 判据 + `docs/README.md`/`docs/README.en.md` 索引）；实现 `d3e0c8e`（上述 7 文件，8 insertions / 8 deletions）。

### 4.2 读数

**干净工作树对照（§2 判据 1，均不含用户 WIP）**：

| 工作树 / 档 | arkvm | crypto | net-virtio | icount-stack |
|---|---|---|---|---|
| T104 `93d9e92` | `ARKVM-GATE OK` | `CRYPTO-GATE OK` | `NET-VIRTIO-GATE OK: 10 项全过` | `ICOUNT-STACK-GATE OK`，10 passed / 0 failed，tcpip 读数 `total=8192 used=1416`（17%） |
| HEAD `c51a896` | FAIL：guest 输出缺 `[event] wait=0 bits=1`；串口 `[STK] task 16: stack bottom flag overwritten` + `[VM] all 1 instances busy` | FAIL：封装件没跑出 guest 输出（`hello, ark_vm`）；`[STK] task 16` + `[VM] all 1 instances busy` | FAIL 3 项不成立：qemu-run（缺 seq 1/2/3 reply、`ping: 3/3 ok`、stats、done）、pcap（无 ARP reply / 无 echo req/rep）、no-nic（send failed 序列空） | `9 passed, 1 failed`：qemu-shift5 缺 `[fork] PASS`，非演示任务 task 17 栈底被踩 |
| HEAD + `-DARKRTOS_USE_LASX=0` | `ARKVM-GATE OK`（loongarch64 PASS，7/7 自检） | 未单独复跑（与 arkvm 同 task 16 同因） | `NET-VIRTIO-GATE OK: 10 项全过` | `ICOUNT-STACK-GATE OK`，10 passed / 0 failed，tcpip 读数 `total=8192 used=3292`（40%） |

**task 身份映射（十档构建 ELF 6161120 B 的 `nm -n`）**：task 17 entry `0x266af0` = `arkrtos_net_task`（`kernelsrc/src/arkrtos_net.c`，prio 14，`ARKRTOS_NET_TASK_STACK_WORDS` 1024 字 = 4 KB）；task 16 = VM 宿主任务（`kernelsrc/components/arkvm/arkrtos_arkvm.c`，`ARKRTOS_ARKVM_STACK_BYTES` 3072 B）；net 档串口 `[boot] net task=16`（`example/qemu_loongarch64/net_demo.c` 的 `NET_DEMO_STACK` 512u = 2 KB）。net 档另见 `[STK] task 19`（prio 8 entry `0x29b910`，身份未最终确认，疑 lwIP/tcpip 侧任务），作为同因旁证记录、不在本批修复范围。

**修复后读数（干净 worktree，提交 `d3e0c8e`，四项串行各跑 1 次全部通过，无间歇失败）**：

- `python tools/arkvm_gate.py`（全 4 档）：`loongarch64: PASS（第 1 次启动）`、`riscv32: PASS（第 1 次启动）`、`mps2_an386: PASS（第 1 次启动）`、`mps2_an386_nolinux: PASS（第 1 次启动）`；每档「日志变异自检 7/7 抓到」；`跨目标一致性：PASS`、`跨目标判据变异自检 1/1 抓到`；**`ARKVM-GATE OK`**（退出码 0）。（预演 worktree 只跑了 `--target loongarch64`，同样 `ARKVM-GATE OK`。）
- `python tools/crypto_gate.py`：宿主用例 `host/crypto: PASS`、`host/cryptoreq: PASS`；python selftest `12 checks, 0 fails`；跨语言对拍 PASS；关档自证 `USE_CRYPTO=0 时目标文件零符号` PASS；QEMU LA64 端到端 PASS（封装件同读数 + 篡改件停在 verify）；日志变异自检 5/5 抓到；**`CRYPTO-GATE OK`**（退出码 0）。
- `python tools/net_virtio_gate.py`：10 项全过（default-off / kconfig-wired / features-guard / makefile-wired / build-on / qemu-run 六类读数 / pcap 9 帧 MAC `52:54:00:12:34:56` id=16722 / no-nic 三次 send failed + `0-3 FAIL` / self-check 10 种坏日志坏 pcap 全判红 / restore 复位默认档）；**`NET-VIRTIO-GATE OK: 10 项全过`**（退出码 0）。
- `python tools/icount_stack_gate.py`：源码 pin 4 项 ok（`stack-value-pair` 两个取值 = 2048 / 512，`stack-socket-cond`，`lwip-task-stack`，`thread-new-bound`）；解析器自检 10 种合成日志 ok；`tier-build` 十档镜像 6161120 B；`qemu-shift5` 45 s 无 FATAL、`[fork] PASS`、fork 后仍跑多轮；`stack-check-ok`；`tcpip-stack-headroom` **task 12 tcpip 栈 total=8192 used=4132（50%）free=4060**；`restore-default-build`；**`10 passed, 0 failed`**、**`ICOUNT-STACK-GATE OK`**（退出码 0）。对照读数说明：LASX=0 档 3292（40%）、T104 1416（17%），差异来自 LASX 帧开销与任务集合不同，仍满足 <90% 判据。
- **默认档构建告警**：同一干净 worktree 上 `make -f example/qemu_loongarch64/Makefile clean` 后默认档全量构建 rc=0，输出中 `warning` 计数 **0**。
- 预演 worktree（HEAD + 同 7 文件改动）四项读数与上述一致（`ICOUNT-STACK-GATE OK` 同读数 used=4132，50%）。
- `ci_gate.check_encoding_eol()`、`ci_gate.check_doc_index()` 通过（见回填提交）。
- 全量 `ci_gate` 与 13 档覆盖率并集已按 §1.2 第 6 条在 2026-12-23 用户确认后复跑，读数见 §4.3。
- 读数来自 QEMU（L2），不是真机；未改 §2 判据数值。

### 4.3 全量门禁与 13 档覆盖率并集（2026-12-23 用户确认后复跑）

- `ci_gate.py --jobs 8 --timeout 2400` → **141 passed / 2 failed / 0 skipped（local profile）**。2 项失败均为既有项、与 T109 改动无关：① `api-doc`：`reference is stale, regenerate and commit it`（用户 17 个 WIP 头文件尚未提交，既有预期，不提交、不改判据）；② `smp-sym`：`tick=1000 ms=68502 d_ms=500 ms_svc=68502 svc_ok`（输出停在 `[B] woke, round=140 tick=139004` 附近，属 T103/已知限制已记载的既有间歇，T108 复跑 6 次中出现 5 次；本批未改 smp-sym 相关代码；本轮未跑第二次全量、未单独复跑 smp-sym 声称修复）。T109 相关与基线门禁全绿：`arkvm`（LA64 + RV32 QEMU，`ARKVM-GATE` 项）、`crypto`、`net-virtio`（`NET-VIRTIO-GATE OK: 10 项全过`）、`icount-stack`（10 passed, 0 failed、tcpip used=4132 / 50%）、`warn-clean`（322 个宿主可编 TU）、`analyzer`（70 TU analysed、0 diagnostic）、`la64-build`（0 warning / 0 error）、`linux-abi-host`（14486 checks, 0 failed）、`config-generated`、`features-switches`（137 gate(s)）、`coverage-host`（83 个宿主模块）、`encoding` / `mixed-eol` / `format` / `doc-index` / `evidence-levels` / `remote-ci`。
- `coverage_gate.py --jobs 8 --timeout 2400` → **`COVERAGE-GATE OK  (83 个模块，行覆盖率均不低于基线)`**；`ok arkrtos_linux_abi 98.14%  (基线 97.60%)`。未改 `tools/coverage_gate.py` / `tools/coverage_baseline.json`、未 `--update`。
- 13 档覆盖率并集（`arkrtos_linux_abi.c`，与 T107/T108 同一并集脚本口径）**24136/24594 = 98.1378%**，未覆盖 458 行，与 T107/T108 持平（T109 不改 `kernelsrc` linux ABI 生产代码，只改栈预算常量与生成头，预期不变，实测一致）。逐档（本轮 `coverage_gate` 日志）：`linuxabi` 91.39%、`linuxabifork` 93.43%、`linuxabi64` 91.48%、`linuxabioff` 空目标、`linuxabifutex` 94.08%、`linuxabifilemap` 91.55%、`linuxabiselect` 94.62%、`linuxabisocket` 97.65%、`linuxabi64sock` 97.37%、`linuxabisched` 91.55%、`linuxabiarm` 9.89%、`linuxabiarmfilemap` 9.80%、`linuxabisigio` 91.48%。
- `ci_gate.check_encoding_eol()`、`ci_gate.check_doc_index()` 通过。
- 读数仍来自 QEMU（L2），不是真机；未改 §2 判据数值。
