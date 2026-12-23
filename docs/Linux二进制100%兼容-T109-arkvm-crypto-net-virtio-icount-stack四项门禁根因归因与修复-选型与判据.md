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

（待回填）

### 4.2 读数

（待回填）
