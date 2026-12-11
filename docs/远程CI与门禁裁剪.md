# 远程 CI 与门禁裁剪

**[简体中文](远程CI与门禁裁剪.md) | English([远程CI与门禁裁剪.en.md](远程CI与门禁裁剪.en.md))**

这页只说一件事：把 `tools/ci_gate.py` 放到 Gitee 的 runner 上跑之后，**哪些检查
真的跑了、哪些没跑、为什么**，以及怎么在不骗人的前提下看这份日志。

一句话：远程档跑的是**裁剪过的项集**，`skip` 不等于 `pass`；日志里有一行
`NOT VERIFIED on this run: ...` 把所有没跑的检查列出来。

## 1. 为什么需要裁剪

`ci_gate` 的四十几项里有 17 项要驱动**只存在于开发机上的工具链**：

| 工具链 | 谁在要它 | 用在哪 |
|---|---|---|
| Keil `armclang` | `tickless` `rtstat` `eset-syntax` `waitmulti-syntax` `waitq` `smp` `seccheck` `swap` | 用 `-fsyntax-only` 编「开关打开档」的 TU |
| `arm-none-eabi-gcc` | `arkmake` | 板上 make 的语法档 |
| LoongArch64 / RISC-V 交叉 gcc | `paging` `elf` `modld` `payload-sign` `stack-guard` | `paging_gate.py` / `elf_gate.py` / `modld_gate.py` 等真编两套 TU、跑负向用例 |
| RV32 交叉 gcc（要 GCC 10+，`-fanalyzer`） | `analyzer` | 逐 TU 跑路径敏感静态分析（48 个 TU + 两条喂毒自检） |

Gitee Go 的 runner 上这些一个都没有。三种糊弄法都不接受：

* 让它们在 runner 上**照旧去跑** ⇒ 每次构建都是一片假红（缺工具链被报成「代码坏了」）；
* 干脆**从表里删掉** ⇒ 本机也不再跑，真回归没人看得见；
* 把**缺工具链说成通过** ⇒ 这是最坏的一种，等于把门禁变成装饰。

所以做的是第四种：`--remote` 模式下这些检查**显式跳过并单独报数**，末尾打印
清单，退出码只看真失败。

## 2. 远程档的读法

`.workflow/ci.yml` 在 master 上每次 push 触发一次：

```
python3 tools/ci_gate.py --remote
```

日志末尾长这样（下面是本机 2026-11-18 用 `--remote` 跑出来的实际读数，runner 上
应当一致）：

```
skip tickless                   needs armclang (Keil MDK) (not on the runner)
...
skip stack-guard                needs LA64 / RV32 cross gcc (not on the runner)
skip analyzer                   needs RV32 cross gcc with -fanalyzer (GCC 10+) (not on the runner)
ok   remote-ci                  workflow calls the gate with --remote; 17 skipped check(s) all named in the table

30 check(s) passed, 0 failed, 17 skipped (remote profile)
NOT VERIFIED on this run: analyzer, tickless, arkmake, rtstat, eset-syntax,
waitmulti-syntax, waitq, smp, seccheck, swap, paging, elf, shell-auth, modld,
payload-sign, stack-guard, sec-crc
```

三条口径：

1. **`skip` 行不是 `ok` 行**：它们不进 `PASSED`，也不改退出码；一条都没跑过的
   检查不可能因为「没跑」而被读成「通过」。
2. **`remote-ci` 是一项真检查**：它确认 `.workflow/ci.yml` 存在、真的指向
   `tools/ci_gate.py` 且带了 `--remote`，确认 `LOCAL_TOOLCHAIN` 里每个名字都
   在 `CHECK_TABLE` 里（名字写错会让本机检查在 runner 上照旧去要工具链），
   并且（2026-11-22 起）校验工作流的**结构自洽**：顶层四个字段齐全、
   `triggers.push.branches.precise` 含 `master`、`stage -> steps -> build@python`
   这条路走得通、该步骤有 `pythonVersion`、`commands` 里真有
   `python3 tools/ci_gate.py --remote`。有 PyYAML 时走真解析，没有时退化成
   对扁平文本的 token 断言——**少了解析库只会让校验变粗，不会让它变绿**；
   变异自检（把 `- master` 改成 `- mainline` 并删掉 `pythonVersion`）会同时
   报出四条红。
3. 本机跑的仍然是**全量档**（`python tools/ci_gate.py`），远程档只是补充，
   不替代本机读数。
4. **本机全量档可以并行**：`python tools/ci_gate.py --jobs 12`（`auto` 或 `0`
   = 核数；缺省仍是 1，CI 用的就是缺省档）。每项检查本来就是独立 subprocess
   加自己的临时目录，并发不改变任何一项的判据；输出仍按检查表顺序打印（先跑
   完的缓存着），末尾 `slowest:` 一行给出耗时前十。`--timeout S`（默认 1200 s，
   `0` = 关）是单项看门狗：到点杀掉并记 `FAIL`，而不是让整条门禁吊死——2026-12-09
   实测 `task-host` 里一处 WFE 重试环空转，串行档因此整场没有读数。
   `coverage-host` 自己也并行（`--jobs` 经 `ARKRTOS_GATE_JOBS` 传下去），12 核下
   它从「整条门禁唯一的单线程长尾」降到 59 s 量级。串行语义与退出码一字不变。

### 本机跑法的环境（2026-12-11 钉死）

全量档要在 **MSYS2 的 bash**（`D:/AItools/msys2/msys64/usr/bin/bash`）里跑，
不要在 Git Bash 里跑；启动前把下面几项摆正（每条都是踩过的假红，不是预防性建议）：

```bash
export PATH="D:/AItools/msys2/msys64/mingw32/bin:D:/AItools/msys2/msys64/ucrt64/bin:D:/AItools/msys2/msys64/usr/bin:/d/PortableGit/cmd:$PATH"
export TMP='D:/AItools/tmp' TEMP='D:/AItools/tmp' TMPDIR='D:/AItools/tmp'
export CC="D:/AItools/msys2/msys64/mingw32/bin/gcc.exe"
export ARKRTOS_HOST_CC="D:/AItools/msys2/msys64/mingw32/bin/gcc.exe"
export ZIG_GLOBAL_CACHE_DIR='D:/AItools/tmp/zig-cache' ZIG_LOCAL_CACHE_DIR='D:/AItools/tmp/zig-cache'
export PYTHONUTF8=1 PYTHONIOENCODING=utf-8
```

1. **bash 必须是 MSYS2 那一份**。`fdt` 的宿主自检（`tools/dts/test_fdt.py`）要在
   含中文的仓库路径下链接 `.exe`；从 Git Bash 启动时 msys2 的 `ld` 把路径按 GBK
   解释成乱码，7 个板子全报 `cannot open output file D:\<乱码>\...: No such file
   or directory`。同一份脚本换到 MSYS2 bash 下 7/7 全过。
2. **`ucrt64/bin` 要在 PATH 里**：`qemu-system-*` 与 `arm-none-eabi-gcc` 都在那儿，
   `smp` / `imx6ul-*` / `paging` / `elf` / `smp-sym` 靠 `which` 找它们，缺了就变成
   「找不到 qemu（跳过＝假绿）」。
3. **`TMP` / `TEMP` / `TMPDIR` 要给 `D:/AItools/tmp`（Windows 路径）**：不设时
   MSYS2 的 `cc1` / `as` 回退到 `C:\Windows`，报 `Fatal error: can't create
   C:\Windows\ccXXXX.o`。这同时是本机红线——临时文件不许落 C 盘。
   写 MSYS 风格的 `/d/AItools/tmp` 也「看起来能过」：登录 bash（`bash -l`）启动原生
   进程时会把 `/d/...` 转成 `D:\...`。但那条转换只在 `-l` 下成立，且**不登录的
   bash 根本不把 `TMP` 传给原生子进程**——2026-12-11 实跑时，原生 python 的
   `tempfile.gettempdir()` 直接回 `C:\Windows\Temp`，`format` / `encoding` /
   `api-doc` / `layout-check` 等用临时文件的检查 0.1 s 集体假红。要 Windows 路径，
   不要依赖转换。
4. **`CC` 与 `ARKRTOS_HOST_CC` 都指到 mingw32 的 gcc，且 `mingw32/bin` 排在
   `ucrt64/bin` 之前**：`ucrt64/bin` 摆在最前时 `which gcc` 会选中 ucrt64 那份
   （x86_64，不是 i686/ILP32），它的 binutils 在非 ASCII 路径下同样报上面那条
   `cannot open output file`；更隐蔽的是 `ci_gate._find_host_cc()`——它只认
   `ARKRTOS_HOST_CC` 和 `HOST_CC_CANDIDATES`，都没有时回退 `which gcc`，一旦落到
   ucrt64 的 x86_64 gcc，会有 16 项 host 检查集体假红（`warn-clean` 报 72 TU /
   1175 告警、`linux-abi-host` futex want 0x3 got 0x4 等），看着像代码坏了。
   所以除了 `CC`（`test_fdt.py` 的 `find_gcc()` 优先读它）外，`ARKRTOS_HOST_CC`
   也要钉到 mingw32，把 PATH 顺序一并摆正。
5. **zig 的 cache 要显式给**：`musl-dyn` 用 `zig cc` 编夹具，MSYS2 的 `HOME` 下
   `AppData` 不可解析，zig 报 `unable to resolve zig cache directory:
   AppDataDirUnavailable`；把两个 `ZIG_*_CACHE_DIR` 指到一个可写目录即可。
6. **PATH 里要有 `git`**：MSYS2 bash 自身不带 git，`ci_gate._run_check()` 起子进程
   第一件事就是 `git`，没有会报 `FileNotFoundError: 'git'`，一堆依赖 git 的检查
   集体 FAIL。把 `/d/PortableGit/cmd`（或本机 PortableGit 的 `cmd` 目录）放进 PATH。
7. **`PYTHONUTF8=1 PYTHONIOENCODING=utf-8`**：不加时，门禁里含希腊字母（`:η`）
   的输出会触发 `UnicodeEncodeError: 'gbk' codec can't encode '\u03f5'`，进程直接崩。
   Python 自身也要用 `env -u PYTHONHOME -u PYTHONPATH` 起（宿主 `PYTHONHOME` 指向
   C 盘 3.12，会 `SRE module mismatch`）。

8. **一轮门禁被中途 kill 后，不要直接接着跑下一轮**：并行档把 28 项共用
   `build/<板>` 的检查放进互斥泳道，但那只是「彼此不并发」。上一轮被杀掉时，
   它起过的 `make` / `qemu-system-*` 子进程可能还在改同一棵树，下一轮的
   `linux-abi` 就会用一个别人正在重编的镜像，跑出 `[rseq] 17 != 16`、
   4 条 FAIL 这种「代码没坏、读数对不上」的红（2026-12-11 实跑过一次：
   单独复跑 `tools/linux_abi_gate.py` 全绿，清掉 `build/qemu_loongarch64`
   再跑全量也全绿）。收场办法：先确认没有残留 `qemu-system-*` / `make`，
   再清 `build/qemu_loongarch64`，然后重跑。

`tools/arkvm_gate.py` 自己解决了第 2、3 条：它在 `build()` 里把 `ucrt64/bin` 与
`usr/bin` 前置进子进程 `PATH`、把 `TMP*` 钉到 `D:/AItools/tmp`，所以单独跑它不
依赖上面这套 export；它另外把 `make` 用绝对路径调（Git Bash 的默认 PATH 没有 make）。

## 3. 远程档覆盖到什么（以及不覆盖什么）

**在 runner 上真跑的**：结构类（分区孪生、单一地址源、编码/行尾、文档索引、
API 新鲜度、布局、无分区头、Kconfig 生成物、DTS 生成物、发行一致性、软总线
同步头）+ 宿主编译与运行类（utest/sdk-stdio/sbuf/mempool/mq/sync/eset/waitmulti/
loader/fifo/fault/coverage/warn-clean/sign-host）+ `remote-ci` 自身。

注意 `warn-clean` 用的是宿主 gcc（`-Wall -Wextra -Wshadow`），runner 上有；
`analyzer` 要的是带 `-fanalyzer` 的 **GCC 10+**，本机只有交叉编译器那一份，
所以远程档跳过它——这和 `warn-clean` 是两件事，别混读。

**没跑的四类，各自的替代取证在哪**：

| 没跑 | 替代取证 |
|---|---|
| Keil 语法档（tickless/rtstat/eset/waitmulti/waitq/smp/seccheck/swap/sec-crc） | 开发机上 `python tools/ci_gate.py` 全量跑；判据是那一行的 `ok`/`FAIL` |
| `arkmake` | 同上 |
| 分页 / ELF / shell-auth / modld / 栈守卫 / 尾部签名（LA64 + RV32） | 同上；另有 QEMU 实跑读数（见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md)） |
| 静态分析（`analyzer`，RV32 + `-fanalyzer`） | 同上；判据是 `tools/analyzer_gate.py` 的 `ANALYZER-GATE OK (48 TU, 0 diagnostic, 2 self-check probes fired)` |
| Keil 工程构建（`--build`，本来就不在远程档） | 开发机 `--build` + 真机回归 |

## 4. 本文件的状态（未验证部分写死）

* **工作流文件本身未验证**：本机没有 Gitee Go runner，`.workflow/ci.yml` 的
  schema 是按 Gitee Go 帮助中心（「触发事件」「任务编排」）的字段写的，第一次在
  网页上启用流水线时以平台校验结果为准。**2026-11-22 收窄**：文件与它自己
  声明的那套字段是否自洽，已由 `remote-ci` 本机校验（见 §2 第 2 条）；仍然
  未验证的只是「Gitee Go 平台认不认这套字段」和「runner 上的真实读数」。字段用到的只有：`version` / `name` /
  `displayName` / `triggers.push.branches.precise` / `stages[].stage.name` /
  `displayName` / `strategy` / `trigger` / `steps[].step: build@python` /
  `pythonVersion` / `commands`。
* **runner 上的读数未验证**：`--remote` 的**本机**行为已有读数（上一篇引用的
  30/0/17），但「runner 上 Python 3.9 + 系统 gcc 能不能让 30 项全过」没跑过。
  已知的两处风险：`coverage-host` 需要 `gcov`；`api-doc` 需要
  `git diff` 在工作区可读（Gitee Go 检出是普通 clone，应当满足）。
* 因此**不得把「远程档存在」读成「门禁已经离开本机」**：它只是多了一条在别处
  跑的证据链，真失败的发现仍然主要靠本机全量档。

## 5. 接进来之后还剩什么

1. runner 上第一次真跑，把 `NOT VERIFIED` 清单与失败项记进这页（这一步只能看到
   结果才能写，不预填）。
2. 想让 Keil 那半边也上云，需要自建 runner（装 MDK）或者把语法档改写成
   `arm-none-eabi-gcc` 能编的形态——后者会改动「用哪个编译器代表板上答案」这个
   口径，得先定。
3. **真静态分析已接**（2026-11-18）：`analyzer` 项用本机交叉工具链的 GCC 10
   `-fanalyzer` 跑 48 个 TU，判据与边界写在 [欠账盘点](欠账盘点.md) 的静态分析行。
   它和远程 CI 在这一点上分道：分析只在有工具链的机器上跑，runner 上显式 skip。
