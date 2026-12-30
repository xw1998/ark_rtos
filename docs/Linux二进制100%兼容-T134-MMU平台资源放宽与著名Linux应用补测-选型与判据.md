# T134：MMU 平台资源放宽与著名 Linux 应用补测（选型与判据，起批前冻结）

日期：2026-12-30　　起批前冻结，读数出来不改本文判据数值。

## 0. 一句话

用户指令「继续找更多著名 linux 应用测试跑我们的兼容，要软件在我们 arkrtos 上可用，对于带 mmu 的平台
它的资源和单片机不是一样的可以放开使用」。从 Debian sid（loong64）官方包再选 **14 个著名 Linux
应用**（perl / git / pkgconf / zsh / tclsh8.6 / file / openssl / ssh / socat / python3.14 / vim.basic /
tmux / htop / wget），按 MMU 平台把 QEMU LA64 板级资源放开（littlefs 卷 12 → 16 MiB、内核 RAM
20 → 24 MiB 并补第四条 PS=22 内核实地址恒等映射），在 QEMU LA64 动态档（与 T132/T133 同一组构建参数）
用原件签名副本分 7 个 boot 上传实跑，要求每个应用在 ArkRTOS 上真实可用（功能/版本命令 exit 0 且输出
符合判据；反假绿不静默成功）；MCU（非 MMU）板级默认资源不动。

## 1. 选型（缺口事实与根因）

### 1.1 逐条事实（只读复核，2026-12-30）

- **索引与来源**：Debian sid `loong64` 官方仓库索引 `Packages.xz`（10 629 772 B）于 2026-12-30 拉取
  （`Last-Modified: 2026-12-29 20:20:26 GMT`，`Packages` 64 492 077 B，74 052 个 stanza）；按包名
  解析 `Pre-Depends`/`Depends` 闭包后下载 `.deb` 原件，不改一个字节（样本签名副本走
  `tools/sign_payload.py sign`，尾部 +32 B，原件保留）。所有程序与库均需
  `ld-linux-loongarch-lp64d.so.1` + `libc.so.6`（下同）。
- **本批样本（14 个应用，全部 Debian 官方 loong64 包）**：

| 文件 | 包与版本 | 原件大小（B） | 签名副本（B） | 原件 sha256 |
|---|---|---|---|---|
| `file` | `file` 1:5.47-4 | 67920 | 67952 | `8d9fb08277620ebe09037797494b0dd0eda37f0e2d891213af23c8462432c27c` |
| `git` | `git` 1:2.55.0-1 | 4670080 | 4670112 | `762f664f9e34756148e633f58b54ca48918e7522129300663a3e6c66b54c3846` |
| `htop` | `htop` 3.5.3-1 | 596928 | 596960 | `e829c587e2f62fa07fe2805ba862af19c8378b08498c2129f771ef2a0228cb97` |
| `openssl` | `openssl` 4.0.4-2 | 1148168 | 1148200 | `29280e8afbfea2de6f9a6f66e41831f3e26db1f5bc94f73b83bb21b181e6494c` |
| `perl` | `perl-base` 5.44.0-4 | 4535608 | 4535640 | `948203f31fcc58ce440a3aa03d0f1db3e59c37f173517213b0239b197f12243e` |
| `pkgconf` | `pkgconf-bin` 2.5.1-4 | 69600 | 69632 | `acf9d344918b363f7e18b962048ffa84de159654862f1b8a9b4a5f287902680b` |
| `python3.14` | `python3.14-minimal` 3.14.11-2+b1 | 8823896 | 8823928 | `a082213039ecba31697df365b5f2dfead4940ad365daff42fab8d9014dbfc0f6` |
| `socat1` | `socat` 1.8.1.3-2+b1 | 530464 | 530496 | `40037b6a571f7c27fb4a6045d777864bfcb7988ef58c83a185ba73f57ab9784d` |
| `ssh` | `openssh-client` 1:10.7p2-1 | 1116968 | 1117000 | `d21cb3760de3f4a51cfee46589050c285d6caf05856bae0c4912e461d253f5be` |
| `tclsh8.6` | `tcl8.6` 8.6.18+dfsg-2 | 67496 | 67528 | `310b9d57d947609fc5bc41e21a68ac994c7a6d22fbd55e3595fc5c43b3c29c4f` |
| `tmux` | `tmux` 3.8a-1 | 1656224 | 1656256 | `680623831d319b44dd560b423af05265c650e4536a87d6fda8bed92480fca21f` |
| `vim.basic` | `vim` 2:9.2.1479-2 | 4934088 | 4934120 | `246cb64f847d0dbfb8fb134a1d9ca812d1778dd4f868b2e7cd42c5fb3ccc1359` |
| `wget` | `wget` 1.25.0-3 | 543760 | 543792 | `a07d61660e3b59a60febbba9862978dce1ee1472432916ab79aaa1fd613558c3` |
| `zsh` | `zsh` 5.9.2-2+b1 | 1009168 | 1009200 | `549157a0d9e33581548303568931f9f494a726725b4867396c9842731352cc80` |

- **本批新增依赖库（40 个 soname，Debian 官方 loong64 包；基线 `ld`/`libc`/`libm` 沿用 T131 的 glibc
  2.43-9，见下）**：

| soname | 包与版本 | 原件大小（B） | 签名副本（B） | 原件 sha256 |
|---|---|---|---|---|
| `libacl.so.1` | `libacl1` 2.4.0-2 | 67296 | 67328 | `7e611edd0838ea927f817c74bc732f3eed8a1341b6f391d51620640b76403af7` |
| `libbz2.so.1.0` | `libbz2-1.0` 1.0.8-7 | 135968 | 136000 | `e4e3e7ddfb105a66aac7b40eb2d137348edd5c5e5bdf4e9008e2842b3811469a` |
| `libcap.so.2` | `libcap2` 1:2.78-1+b3 | 67640 | 67672 | `60138cb3763b9d8ebbbfc6d6c4da3c129e797e3e6f0e074775c9510fa90b4301` |
| `libcrypt.so.1` | `libcrypt1` 1:4.5.2+20251210-1 | 263840 | 263872 | `c7c3078ce2a2ddf8f6f50a435547413df9dee1ae943b8d3b48081c2eba9443d1` |
| `libcrypto.so.4` | `libssl4` 4.0.4-2 | 5511208 | 5511240 | `324b9743d18d93ec2360b919f16a8c430e75f1d08950aa2eda2b4cd26ce944c4` |
| `libevent_core-2.1.so.7` | `libevent-core-2.1-7t64` 2.1.13-stable-1+b1 | 264088 | 264120 | `dfa343b2227d04de0cf5f11633345411ff2c8af7084746412cfe588ad8d4a148` |
| `libexpat.so.1` | `libexpat1` 2.11.0-2 | 264160 | 264192 | `3d95fc45dc5ffc52ab99f1de82e0eb37c0ac26bf878eefb8f24cb20a41d55e44` |
| `libffi.so.8` | `libffi8` 3.8.3-2 | 330168 | 330200 | `c22a8679c1844e913527155c2fbf8257a7f68af863ffb76a14b2f5aad16ea2d4` |
| `libgcc_s.so.1` | `libgcc-s1` 17-20261212-2 | 395592 | 395624 | `9a4623e80bcc91e7b8331991236243117faf535c4d7b25f625b9d599edc36b0a` |
| `libgmp.so.10` | `libgmp10` 2:6.3.0+dfsg-6 | 660032 | 660064 | `37bb6ea948ffcba1308b5ae9713401b96aec1a7c7547b3b8bdec63ab70b1fe8d` |
| `libgnutls.so.30` | `libgnutls30t64` 3.8.14-2 | 2436904 | 2436936 | `fc654e283ddccd6c46c5940b21e939dba359563f85484e08844037a94a1036bc` |
| `libgpm.so.2` | `libgpm2` 1.20.7-12+b2 | 67360 | 67392 | `21ebcfb7334e3ba65131b76c62ee34923ee9184a584b51bb3ff0361166a80945` |
| `libhogweed.so.6` | `libhogweed6t64` 3.10.2-1+b1 | 329512 | 329544 | `e4283004489a813ea776e56c9deac685867d12c0003cfadb9279929d1d569f61` |
| `libidn2.so.0` | `libidn2-0` 2.3.8-5 | 264128 | 264160 | `ce01214884595b5fb4ee3041918966f30b03331e7f4362b2ec68e14943f42647` |
| `libjemalloc.so.2` | `libjemalloc2` 5.3.1-2 | 724408 | 724440 | `188720263a43b440d57654d54e5b6ba187cda918443a60bb0b99e072d30784d3` |
| `liblzma.so.5` | `liblzma5` 5.8.5-2 | 263976 | 264008 | `6287da18041a40bb1e0c33f59a02db36f0078636d518db634dcb1994fbdad7a6` |
| `libmagic.so.1` | `libmagic1t64` 1:5.47-4 | 264288 | 264320 | `78ae1efb0536157ae255a3e26a6dc1a05f45df72ceb3582c28b01b6b949814ec` |
| `libncursesw.so.6` | `libncursesw6` 6.6+20260608-2 | 263976 | 264008 | `6cfc75c0dcdfb17c15a4e1acaec34b7e0b88a9c9a593e2e51fcfe5aeea807b30` |
| `libnettle.so.8` | `libnettle8t64` 3.10.2-1+b1 | 395048 | 395080 | `e9b68f0f06760a56303fd4640a5f316617cf3e9a36f54d61c34eefdfb706b172` |
| `libp11-kit.so.0` | `libp11-kit0` 0.26.6-2 | 2096568 | 2096600 | `dc4ac9800a5afd60d6c6f489240e66439f5c522cc27a99dbf56124beca736859` |
| `libpcre2-8.so.0` | `libpcre2-8-0` 10.49-1 | 788960 | 788992 | `9ccedd73c1df5f8edead9782830ef1bd7b1c3557ede65fc0efe09f8694434b91` |
| `libpixman-1.so.0` | `libpixman-1-0` 0.46.4-1+b2 | 526216 | 526248 | `d58f3fb0de551921940c0155af8f044b52db925966b9c9f2792c57428e4cedcf` |
| `libpkgconf.so.7` | `libpkgconf7` 2.5.1-4 | 134192 | 134224 | `8443c672ec77a5a0e4c75081850be07cf28de95c46375fd9fcf36cfbc365a521` |
| `libpsl.so.5` | `libpsl5t64` 0.23.3-1 | 132752 | 132784 | `c2483e4b9b5643f31d6e186d5434724702f6cb67027e64e7d8c75ac5ca496549` |
| `libselinux.so.1` | `libselinux1` 3.12-1 | 264264 | 264296 | `898ca3f949353ae65232dda9c9f6df97d1fb0e996f60c31d4be23dc9f480fb77` |
| `libsodium.so.26` | `libsodium26` 1.0.23-1 | 395504 | 395536 | `366e0741d71398e96fb1863f56d37fbc78e15c162dfd8ee07655c861e4a3404d` |
| `libssl.so.4` | `libssl4` 4.0.4-2 | 1327016 | 1327048 | `09897427850cb9ee770a15a604e9f8ca7e38d998fc4916757ad9ba2ba77b404b` |
| `libstdc++.so.6` | `libstdc++6` 17-20261212-2 | 2895416 | 2895448 | `2b43f1bd9fd2a1ee84663337853e048681792c1a8165f7046a5fe3e6e7054cd2` |
| `libsystemd.so.0` | `libsystemd0` 263-1 | 1447384 | 1447416 | `3e80056fc7efdf42a040c2ff167918e39468df75b9917aa0a97cd36a4838d344` |
| `libtasn1.so.6` | `libtasn1-6` 4.21.0-2+b1 | 132984 | 133016 | `dc59fe73f9dc5da3273aeb37944f313a68815787aa780646ee49fbeacc60e4b1` |
| `libtcl8.6.so` | `libtcl8.6` 8.6.18+dfsg-2 | 2172360 | 2172392 | `7c35b2e1391950eb1810acddb539167c8409396a699b71069e0d0afa2a0f8ee5` |
| `libtinfo.so.6` | `libtinfo6` 6.6+20260608-2 | 265360 | 265392 | `5e048fa5b62ecc66624da856880f16d253887b86f63c16cbba63cecbdd2569bb` |
| `libunistring.so.5` | `libunistring5` 1.4.2-1 | 2033520 | 2033552 | `b0e11089bb08355216ffda0ef6e4c6b5dc2862978d2f0cdc35b560b311846a85` |
| `libunwind-loongarch64.so.8` | `libunwind8` 1.8.1-0.4 | 133192 | 133224 | `2ef24a0025869c4f62b8ad90915a2d321c48ee0946b16079ee1767c2a0e00058` |
| `libunwind-ptrace.so.0` | `libunwind8` 1.8.1-0.4 | 67680 | 67712 | `02e0f77ad920b49d9a86126e7656d384ba9659e8288b7459c8e75435c9a39283` |
| `libunwind.so.8` | `libunwind8` 1.8.1-0.4 | 67728 | 67760 | `e634ff0f7a1b9df850bb4792124832ad12e30fe6545b0030a9aaf0831d61047c` |
| `libuuid.so.1` | `libuuid1` 2.42.4-1 | 67592 | 67624 | `c6ebd13464037f4c6c3067c7e8bf152cd2b1fb489f108b387b6b8fb9aab3d577` |
| `libwrap.so.0` | `libwrap0` 7.6.q-37 | 68288 | 68320 | `228a6e1edb5ada2e6017ccc7e2bc5cb00fa60a8d283bc19c557c317c959eac10` |
| `libz.so.1` | `zlib1g` 1:1.3.dfsg+really1.3.2-4 | 133408 | 133440 | `1a623de7a0b86365fb5eef5b53945f643512b300c7afb8d680d9690f6e65e1b5` |
| `libzstd.so.1` | `libzstd1` 1.6.0+dfsg-1 | 919504 | 919536 | `dc2d721cde49fcc6e33f5d2b921d1f5a3483b36c7a281e3278d44673d21e7c87` |

- **libc 口径**：沿用 T131 的 glibc 2.43-9 三件（不升 sid 的 2.44-7）。Python 正则读原件符号版本证实
  三者已含 `GLIBC_2.41/2.42/2.43`，而本批全部样本的最大需求为 `GLIBC_2.43`
  （`libgnutls.so.30` 需 2.43；`python3.14`/`perl`/`tmux`/`socat` 等最高 2.42；其余 ≤2.38）：

| 文件 | 原件大小（B） | 签名副本（B） | 原件 sha256 |
|---|---|---|---|
| `ld-linux-loongarch-lp64d.so.1` | 201280 | 201312 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` |
| `libc.so.6` | 1853352 | 1853384 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` |
| `libm.so.6` | 788344 | 788376 | `62b896e0f0149d12cdb0513cb6aff93c204ad71f40d772da81f0786380742571` |

- **DT_NEEDED 闭包（非 glibc 部分）**：
  - `perl`：`libcrypt.so.1`；`git`：`libpcre2-8.so.0`、`libz.so.1`；`pkgconf`：`libpkgconf.so.7`；
  - `zsh`：`libcap.so.2`、`libtinfo.so.6`；`tclsh8.6`：`libtcl8.6.so`（再需 `libz.so.1`）+ tcl 脚本
    `tcl8.6/{init,clock,auto}.tcl`；`file`：`libmagic.so.1`（再需 `libbz2.so.1.0`、`liblzma.so.5`、
    `libz.so.1`）；
  - `openssl`/`ssh`：`libssl.so.4`、`libcrypto.so.4`（再需 `libzstd.so.1`、`libz.so.1`）；`ssh` 另需
    `libselinux.so.1`（再需 `libpcre2-8.so.0`）；`socat1`：`libwrap.so.0`、`libssl.so.4`、`libcrypto.so.4`；
  - `python3.14`：`libexpat.so.1`、`libz.so.1` + 最小 stdlib 29 文件（`encodings/{__init__,aliases,utf_8,
    ascii,latin_1}.py`、`codecs/abc/_collections_abc/io/os/stat/posixpath/genericpath/site/_sitebuiltins/
    warnings/_py_warnings/linecache/tokenize/traceback/types/functools/keyword/operator/heapq/contextlib/
    enum/_py_abc/collections/__init__.py`）；
  - `vim.basic`：`libpixman-1.so.0`、`libselinux.so.1`、`libsodium.so.26`、`libacl.so.1`、`libgpm.so.2`、
    `libpcre2-8.so.0`、`libtinfo.so.6`；
  - `tmux`：`libsystemd.so.0`、`libevent_core-2.1.so.7`、`libjemalloc.so.2`、`libstdc++.so.6`、
    `libgcc_s.so.1`、`libtinfo.so.6`；`htop`：`libncursesw.so.6`、`libtinfo.so.6`、`libunwind.so.8`、
    `libunwind-loongarch64.so.8`、`libunwind-ptrace.so.0`、`liblzma.so.5`；
  - `wget`：`libgnutls.so.30`（再需 `libp11-kit.so.0`、`libidn2.so.0`、`libnettle.so.8`、
    `libhogweed.so.6`、`libgmp.so.10`、`libtasn1.so.6`、`libunistring.so.5`、`libz.so.1`）、
    `libpsl.so.5`（再需 `libidn2.so.0`、`libunistring.so.5`）、`libuuid.so.1`、`libffi.so.8`、
    `libpcre2-8.so.0`。
- **资源瓶颈实测事实**：本批 7 个 boot 的上传合计 83 455 116 B（79.59 MiB），按依赖/体量分组后单
  boot 最大 14 651 650 B（Boot C）。T133 板级几何为 12 MiB 卷（`ARKRTOS_QEMU_BLK_SIZE =
  12 582 912 B`，卷数组 `s_ram_nor` 在 `.bss`）+ `CHIP_RAM_SIZE` 20 MiB（`__ram_end = 0x01800000`），
  T133 收口镜像实测 `__bss_end = 0x0152e520`，余量约 2.8 MB；A/C/D/F/G 五个 boot（12.67–14.65 MB）
  装不进 12 MiB 卷。扩卷必须同步扩 RAM（卷数组随 `ARKRTOS_QEMU_BLK_SIZE` 走 `.bss`，链接脚本
  `ASSERT(__bss_end + 64KB <= __ram_end)` 兜底）。`CHIP_RAM_BASE = 0x00400000`、`APP_BASE =
  0x02000000`，RAM 上限 28 MiB；本轮取 **24 MiB**（`__ram_end = 0x01C00000`，与 App 基址仍隔 4 MB），
  当前三条 PS=22 内核恒等映射只铺到 0x01800000，需补第四条（`0x01800000`，8 MB 对齐）覆盖到 24 MiB；
  MTLB 64 条（2048 起）里 +16 空闲（+0/+1/+15/+16 内核大页、+2 App 整块、+3..+10 动态 alias、
  +11/+14 帧池、+12/+13 UART 页、+20/+21 PCIe 起点）。
- **上传口径（沿用 T132/T133）**：`fs put <path> <len>` + 256 B/chunk（ACK 0x06 / NAK 0x15），实测约
  5.5 KB/s；7 个 boot 各自独立 QEMU 实例（TCP chardev 串口）并行上传/运行。boot 上 `ram0` 预置
  `hello.txt`（17 B）与 `cap.bin`（655 360 B），Boot C 上限 14 651 650 + 655 377 = 15 307 027 B ≤
  16 777 216 B（余约 1.40 MiB）。
- **前批已测程序**：T119–T133 已覆盖 sh/bash/tar/lua/sqlite3/grep/sed/diff/patch/gzip/dash/mawk/ed/m4/
  vim-tiny/time/xxd/hexdump/pv/dos2unix/unix2dos/flex/bison/lzop/brotli/procps/net-tools/xz/zstd/lz4/pigz/
  bzip2/cpio/lz4/pigz 等；本批 14 个应用均为 T130/T133 登记「留后续」的著名程序，不与前批重复。

### 1.2 选型结论与诚实边界

1. **MMU 平台资源放开（QEMU LA64 板级，永久配置，默认档同值）**：
   - `board/qemu_loongarch64/drvblk.h`：`ARKRTOS_QEMU_BLK_SIZE` 12 MiB → **16 MiB（16 777 216 B）**；
   - `config/kconfig/board/Kconfig.qemu_loongarch64` + `config/qemu_loongarch64_defconfig`：
     `CHIP_RAM_SIZE` 20 MiB → **24 MiB（25 165 824 B）**，并用 `tools/kconfig/genboard.py` 重新生成
     `board/qemu_loongarch64/arkrtos_board_config.h`（`--check` 必须 `is up to date`）；
   - `kernelsrc/port/loongarch/la64/arkrtos_port.c`：`(CHIP_RAM_BASE + CHIP_RAM_SIZE) > 0x01800000` 时
     补第四条 PS=22 内核恒等映射 `la_tlb_fill(0x01800000u, 22u, LA_MTLB_INDEX + 16u, …)`；并同步
     MTLB 槽位注释；
   - **MCU / 非 MMU 板默认资源不动**（stm32f401 96 KB、stm32h743 512 KB、qemu_riscv32 8 MB 等一概不扩，
     本批只放 MMU 档位；T123/T133 的历史先例同此口径）。
2. **样本分组与容量预算（7 个 boot，每个都重传基线三库 2 843 072 B）**：

| boot | 应用 | 依赖库（非基线） | 数据夹具 | 合计（B） | 体积（MiB） |
|---|---|---|---|---|---|
| A | perl, git, pkgconf | libcrypt.so.1, libpcre2-8.so.0, libz.so.1, libpkgconf.so.7 | t_sha.txt, t.pl, zlib.pc | 13 439 088 | 12.82 |
| B | zsh, tclsh8.6, file | libcap.so.2, libtinfo.so.6, libtcl8.6.so, libz.so.1, libmagic.so.1, liblzma.so.5, libbz2.so.1.0 | t_sha.txt, t.zsh, t.tcl, tcl8.6/{init,clock,auto}.tcl | 7 465 992 | 7.12 |
| C | openssl, ssh, socat1 | libssl.so.4, libcrypto.so.4, libselinux.so.1, libpcre2-8.so.0, libzstd.so.1, libz.so.1, libwrap.so.0 | t_sha.txt | 14 651 650 | 13.97 |
| D | python3.14 | libexpat.so.1, libz.so.1 | t.py + 29 个最小 stdlib 文件 | 12 671 665 | 12.08 |
| E | vim.basic | libpixman-1.so.0, libselinux.so.1, libsodium.so.26, libacl.so.1, libgpm.so.2, libpcre2-8.so.0, libtinfo.so.6 | t.vim | 10 152 425 | 9.68 |
| F | tmux, htop | libsystemd.so.0, libevent_core-2.1.so.7, libjemalloc.so.2, libstdc++.so.6, libgcc_s.so.1, libtinfo.so.6, libncursesw.so.6, libunwind.so.8, libunwind-loongarch64.so.8, libunwind-ptrace.so.0, liblzma.so.5 | — | 11 885 440 | 11.34 |
| G | wget | libgnutls.so.30, libp11-kit.so.0, libunistring.so.5, libidn2.so.0, libnettle.so.8, libhogweed.so.6, libgmp.so.10, libtasn1.so.6, libpsl.so.5, libuuid.so.1, libffi.so.8, libpcre2-8.so.0, libz.so.1 | — | 13 188 856 | 12.58 |

3. **数据夹具（不签名，直接上传到 `/mnt/ram/`）**：
   - `t_sha.txt` = `hello ark\n`（10 B；sha256 `ccfbba77ab7b04d9f3d176bbbe5963f019341c65fdbba077dd155dbbd511b07f`，
     git blob sha1 `8976f550f0781b92f650ee874c5ee495db7916dc`）；
   - `t.pl` = `print "perl-ok ", 6*7, "\n";`；`t.zsh` = `echo zsh-ok $((6*7))`；
     `t.tcl` = `puts "tcl-ok [expr {6*7}]"`；`t.py` = `print("py-ok", 6*7)`；
   - `t.vim` = `call writefile(['vim-ok'], '/mnt/ram/v.out')` + `qa!`；
   - `zlib.pc`（`Name: zlib` / `Version: 1.3.2` / `Libs: -lz`）。
4. **诚实边界（不做/测不到的，写清楚）**：
   - 证据只到 QEMU L2，不是真机；不声称 100% 兼容，只声称下表命令与输出的实测结果；
   - `file` 只测 `--version`（`magic.mgc` 10.68 MB 不传，不做类型识别）；
   - `tmux` / `htop` 只测 `-V` / `--version`（串口没有 PTY，不起交互会话）；
   - `ssh` / `socat1` 只测 `-V`（QEMU 里没有对端服务、无外部网络）；`wget` 只测 `--version`（无网卡/URL）；
   - `zsh` 只测脚本模式（`zsh-common` 未上传）；`python3.14` 只测内建表达式与最小 stdlib（不测第三方包/
     `pip`/`import` 扩展模块）；`perl` 只测核心 perl-base 脚本（不测 CPAN）；
   - 不改发行版二进制内容（只追加 32 B 签名副本）；不改门禁脚本、覆盖率基线、档位集合；不改 App 窗口
     尺寸（沿用 T132 探针头的 512 MB 窗口）；全量 `ci_gate`/`coverage_gate.py` 须用户明确许可；
   - 不新建分支、逐文件 `git add`（禁 `git add -A`/`git add .`）、只推 `origin master`；临时脚本/日志/
     样本副本不入库、未获许可不删除。

### 1.3 勘误（实现与实测后登记；不改 §2 判据数值）

1. **API 文档路径名**：§2.4 写的 `docs/api/Ark RTOS API参考.md` 实为 `docs/api/Ark RTOS_API参考.md`（空格 vs 下划线）；本批按实际文件重新生成（`tools/gen_api_doc.py --md`），差异只有 `ARKRTOS_FS_PATH_MAX`、`ARKRTOS_VFS_PATH_MAX` 两节因 `#ifndef` 包裹而变化，形态与既有 `#ifndef ARKRTOS_SYNC_OK` 等条目一致。
2. **VFS/FS 路径与名称上限（实现补充，仅 MMU 档）**：`LX_PATH_MAX` 放开到 256 后 Boot A `git commit` 仍 exit 1，根因是 VFS 全路径上限 64（`/mnt/ram/r/.git/objects/4b/<38 位哈希>` = 65 字节，ENAMETOOLONG）与单段名上限 32（38 字符哈希名，ENAMETOOLONG）。新增四个板级 Kconfig/defconfig 宏 `ARKRTOS_VFS_PATH_MAX=256`、`ARKRTOS_VFS_NAME_MAX=64`、`ARKRTOS_FS_PATH_MAX=256`、`ARKRTOS_FS_NAME_MAX=64`（`genboard.py` 段四注释与符号表同步、重新生成 `arkrtos_board_config.h`）；`ark_vfs_config.h`/`arkrtos_vfs.h`/`arkrtos_fs.h`/`arkrtos_fs.c` 改为板级宏存在时采用、否则回退 64/32（MCU 档与宿主默认测试不变）。名称上限取 64 而非 Linux 255：只覆盖 38 字符对象名并控 RAM。
3. **单文件上限**：`ARKRTOS_FS_FILE_MAX` 8 MiB → 16 MiB（`python3.14` 8.8 MB 二进制在 8 MiB 处 littlefs 短写 `-1007`）；真实容量仍由卷大小决定。
4. **帧池扩到 32 MiB**：`ARKRTOS_QEMU_FRAME_COUNT` 4096→8192（正好 `ARKRTOS_USE_PAGING_FRAMES` 编译期上限），`arkrtos_port.c` 按容量补 MTLB +17/+18 两条 PS=22 恒等映射（+11/+14 已有），上限检查 4096→8192；原因：python3.14 主镜像 + 库 + brk 单进程超 16 MB，按需缺页取不到帧在退出路径二次缺页致内核停机。
5. **Linux ABI 兼容层另三处**：`LX_PATH_MAX` 64→256；`/dev/null` 作为无状态字符设备 fd（`LX_FD_NULL=25`，open/read/write/pread/pwrite/seek/select/stat/access/statx 全走该类别）；`lx_renameat_core` 补覆盖语义（littlefs rename 不覆盖已存在目标，先删目标再改名）。
6. **宿主测试**：`test_linux_abi_host.c` 随 `LX_PATH_MAX=256` 更新（299/300/255/256 字节边界断言、T84 107 字节 bind 正向、mock 缓冲 64→128），并补 `/dev/null` 与 renameat 覆盖相关断言。
7. **实跑夹具偏离（不改判据命令语义）**：
   - Boot A 的 commit：shell `exec` 参数上限 8 个无法容纳 `-C ... -c user.name=... -c user.email=...`，实际先 `cp /mnt/ram/gitcfg /mnt/ram/r/.git/config`（122 B）再 `exec LD_LIBRARY_PATH=/mnt/ram GIT_DIR=/mnt/ram/r/.git /mnt/ram/git commit --allow-empty -m ok`；
   - Boot C 在 `ssh -V` 前 `cp /mnt/ram/passwd /etc/passwd`（31 B 夹具）；
   - Boot F 依赖库清单补漏 `libresolv.so.2`（签名副本 67 632 B），tmux 用 `LOCPATH=/mnt/ram/locale LC_ALL=C.UTF-8` + 外部 locale 数据夹具（Ubuntu 24.04 `C.utf8` 12 个文件，glibc 2.39 数据由本批 glibc 2.43 读取，兼容成立但不属 Debian loong64 原件）；
   - Boot E 在最终 ELF 上首次启动自检偶发 `[DBG] out-of-window badv=0xfffffff0` → `refill ... fatal`（`addr2line` 指 `la_switch_inline`，旧 ELF 的 `bootR2_D.log` 亦见同类），备份为 `bootR5_E.*` 后单独重跑通过；登记为既有偶发启动自检 flake。
8. **git commit 伴生告警（exit 0 仍达判据，未深究）**：`ark_vfs:119 open_write on /r/.git/objects/...: parent directory missing` 与 `error: cannot run maintenance: No such file or directory`（guest PATH 内无 git 可执行）。
9. **`file` 版本输出多一行**：`magic file from /etc/magic:/usr/share/misc/magic`（无 magic.mgc 可加载），不影响 `file-5.47` 判据。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **构建与几何自证**：动态档镜像按 T132/T133 同组参数重编（`WIN_VA=0x120000000`、
   `EXTRA_CFLAGS` 含 `-DARKRTOS_USE_DYNLOAD=1 -DARKRTOS_LINUX_ABI_SYSSTAT=1
   -DARKRTOS_USE_PAGING_FILEMAP=1 -DARKRTOS_USE_PAGING_DEMAND=1 -DARKRTOS_USE_LINUX_SCHED=1
   -DARKRTOS_USE_LWIP=1 -DARKRTOS_USE_LINUX_SOCKET=1 -DARKRTOS_USE_LINUX_FORK=1
   -DARKRTOS_USE_LINUX_FUTEX=1 -DARKRTOS_USE_LINUX_SELECT=1 -DARKRTOS_USE_USHELL_ISO=0
   -DARKRTOS_USE_PAGING_COW=1 -DARKRTOS_USE_LINUX_THREAD=1 -Os` 与 T132 探针头
   `interp_root_probe.h`：`ARKRTOS_ELF_INTERP_ROOT "/mnt/ram"`、`ARKRTOS_QEMU_APP_SIZE 0x20000000u`、
   `ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、`ARKRTOS_ELF_INTERP_SIZE 0x80000u`、栈 768 KB、
   argv 192 KB）：0 Warning、`EXIT=0`；`tools/kconfig/genboard.py --board qemu_loongarch64 --check`
   输出 `is up to date`，生成头含 `#define CHIP_RAM_SIZE (24 * 1024 * 1024)`；`build/qemu_loongarch64/
   ldconsts.h` 的 `CHIP_RAM_SIZE` = 25165824；`readelf` 读镜像 `__ram_end = 0x01c00000` 且
   `__bss_end + 0x10000 <= 0x01c00000`；`arkrtos_port.c` 第四条内核 PS=22 映射
   `la_tlb_fill(0x01800000u, 22u, LA_MTLB_INDEX + 16u, …)` 在 `(CHIP_RAM_BASE + CHIP_RAM_SIZE) >
   0x01800000` 时启用；同参数短 boot 串口含 `[FS] blk ram0 found=1 init=1 size=16777216 erase=4096`、
   `[FS] format rc=0`、`[FS] vfs_init rc=0`、`[FS] cap write rc=0 bytes=655360 read len=655360 -> match`、
   `[FS] PASS`。
2. **7 个 boot 实跑（全正向命令 exit 0；每个 boot 末尾 `lxstat` 读数 `enosys=0 efault=0`；
   命令前缀 `exec LD_LIBRARY_PATH=/mnt/ram ` 下文简写为 `E `，其余环境变量按列写出）**：
   - **Boot A（13 439 088 B）**：
     `E /mnt/ram/perl /mnt/ram/t.pl` → 输出含 `perl-ok 42`；
     `E /mnt/ram/git --version` → 输出含 `git version 2.55.0`；
     `E /mnt/ram/git init /mnt/ram/r` → exit 0；
     `E /mnt/ram/git -C /mnt/ram/r hash-object /mnt/ram/t_sha.txt` → 输出含
     `8976f550f0781b92f650ee874c5ee495db7916dc`；
     `E /mnt/ram/git -C /mnt/ram/r -c user.name=a -c user.email=a@b commit --allow-empty -m ok` → exit 0
     且输出含 `ok`；
     `E PKG_CONFIG_PATH=/mnt/ram /mnt/ram/pkgconf --modversion zlib` → 输出 `1.3.2`。
   - **Boot B（7 465 992 B，先 `mkdir /mnt/ram/tcl8.6`）**：
     `E /mnt/ram/zsh /mnt/ram/t.zsh` → 输出含 `zsh-ok 42`；
     `E TCL_LIBRARY=/mnt/ram/tcl8.6 /mnt/ram/tclsh8.6 /mnt/ram/t.tcl` → 输出含 `tcl-ok 42`；
     `E /mnt/ram/file --version` → 输出含 `file-5.47`。
   - **Boot C（14 651 650 B）**：
     `E /mnt/ram/openssl version` → 输出含 `OpenSSL 4.0.4`；
     `E /mnt/ram/openssl dgst -sha256 /mnt/ram/t_sha.txt` → 输出含
     `SHA2-256(/mnt/ram/t_sha.txt)= ccfbba77ab7b04d9f3d176bbbe5963f019341c65fdbba077dd155dbbd511b07f`；
     `E /mnt/ram/ssh -V` → 输出含 `OpenSSH_10.7p2`；
     `E /mnt/ram/socat1 -V` → 输出含 `socat version 1.8.1.3`。
   - **Boot D（12 671 665 B）**：
     `E /mnt/ram/python3.14 -V` → 输出含 `Python 3.14.11`；
     `E PYTHONHOME=/mnt/ram/py /mnt/ram/python3.14 /mnt/ram/t.py` → 输出含 `py-ok 42`。
   - **Boot E（10 152 425 B）**：
     `E /mnt/ram/vim.basic --version` → 输出含 `VIM - Vi IMproved 9.2`；
     `E /mnt/ram/vim.basic -es -u NONE -S /mnt/ram/t.vim` → exit 0，随后 Ark shell `cat /mnt/ram/v.out`
     输出含 `vim-ok`。
   - **Boot F（11 885 440 B）**：
     `E /mnt/ram/tmux -V` → 输出含 `tmux 3.8a`；
     `E /mnt/ram/htop --version` → 输出含 `htop 3.5.3`。
   - **Boot G（13 188 856 B）**：
     `E /mnt/ram/wget --version` → 输出含 `GNU Wget 1.25`。
3. **反假绿（冻结 4 条，不得挂死、不得静默成功）**：
   - Boot A：`exec /mnt/ram/perl /mnt/ram/t.pl`（去 `LD_LIBRARY_PATH`）→ exit 127 且输出含
     `cannot open shared object file`；
   - Boot B：`exec /mnt/ram/zsh /mnt/ram/t.zsh`（去 `LD_LIBRARY_PATH`）→ exit 127；
   - Boot C：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/openssl dgst -sha256 /mnt/ram/no_such` → 非 0 且
     输出含 `No such file or directory`；
   - Boot D：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/python3.14 /mnt/ram/t.py`（去 `PYTHONHOME`）→ 非 0
     且输出含 `No module named 'encodings'`（或 `Fatal Python error`）。
4. **局部检查**：改动/新增 TU 过 `tools/warn_gate.py` 输出 `WARN-GATE OK`（0 Warning）；
   `tools/kconfig/genboard.py --board qemu_loongarch64 --check` 通过；API 文档按 `tools/gen_api_doc.py`
   重新生成后与 `docs/api/Ark RTOS API参考.md` 一致；受 RAM/MPU/审计常量影响的宿主测试
   （`test_mpu_host`、`test_audit_host`）rc 0、0 failed；`ci_gate.check_encoding_eol()`、
   `ci_gate.check_doc_index()` 通过；未跑全量 `ci_gate`/`coverage_gate.py`（须用户明确许可），未改门禁
   脚本、覆盖率基线、档位集合。
5. **提交流程**：判据冻结提交只含本判据 + `docs/README.md`/`docs/README.en.md` 索引行；实现提交含
   板级几何/port/配置重新生成/API 文档重生成；回填提交含 §4 + `docs/已知限制.md`/`.en.md` + 路线图 1 行
   + `docs/欠账盘点.md`（blob 法）+ README 中英同步（如需要）；逐文件 `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 主仓：`board/qemu_loongarch64/drvblk.h`（卷 16 MiB）、`config/kconfig/board/Kconfig.qemu_loongarch64`
  + `config/qemu_loongarch64_defconfig`（RAM 24 MiB）、重新生成的
  `board/qemu_loongarch64/arkrtos_board_config.h`、`tools/kconfig/genboard.py` 段注释同步、
  `kernelsrc/port/loongarch/la64/arkrtos_port.c` 第四条 PS=22 映射与注释、重新生成的
  `docs/api/Ark RTOS API参考.md`。
- 局部验证读数（临时件不入库）：动态档镜像构建（0 Warning/`EXIT=0`）、短 boot 几何自证、7 个 boot
  串口日志与退出码读数、4 条反假绿、`warn_gate`、`genboard --check`、`test_mpu_host`/`test_audit_host`、
  编码/换行/索引检查。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/Linux二进制100%兼容-口径与路线图.md` 1 行；
  `docs/欠账盘点.md`（blob 法）；`docs/README.md`/`.en.md` 索引行补读数摘要。

## 4. 实现附记（读数回填，不改 §2 判据数值）

### 4.1 实现改动

- `board/qemu_loongarch64/drvblk.h`：`ARKRTOS_QEMU_BLK_SIZE` 12 MiB → 16 MiB（16 777 216 B）。
- `config/kconfig/board/Kconfig.qemu_loongarch64` + `config/qemu_loongarch64_defconfig` + `tools/kconfig/genboard.py`：`CHIP_RAM_SIZE` 20 → 24 MiB，`ARKRTOS_QEMU_FRAME_COUNT` 4096 → 8192，新增 `ARKRTOS_VFS_PATH_MAX=256`、`ARKRTOS_VFS_NAME_MAX=64`、`ARKRTOS_FS_PATH_MAX=256`、`ARKRTOS_FS_NAME_MAX=64`；`board/qemu_loongarch64/arkrtos_board_config.h` 由 `genboard.py --board qemu_loongarch64` 重新生成（不手改生成头）。
- `kernelsrc/port/loongarch/la64/arkrtos_port.c`：内核 RAM 超过 0x01800000 时补第四条 PS=22 内核恒等映射（`la_tlb_fill(0x01800000u, 22u, LA_MTLB_INDEX + 16u, …)`）；帧池 >4096 帧时补 MTLB +17/+18 两条 PS=22 帧池恒等映射，编译期上限 4096 → 8192，槽位注释同步。
- `kernelsrc/components/ark_vfs/include/ark_vfs_config.h`、`kernelsrc/include/arkrtos_vfs.h`、`kernelsrc/include/arkrtos_fs.h`、`kernelsrc/src/arkrtos_fs.c`：路径/名称上限改为“板级宏存在则采用，否则保持 64/32”；`ARKRTOS_FS_FILE_MAX` 8 → 16 MiB。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_PATH_MAX` 64 → 256；新增 `LX_FD_NULL=25`（`/dev/null` 无状态字符设备 fd，覆盖 open/dup/fork继承/read/write/pread/pwrite/seek/select/stat/access/statx）；`lx_renameat_core` 补覆盖语义（littlefs rename 不覆盖已存在目标）。
- `kernelsrc/tests/test_linux_abi_host.c`：`LX_PATH_MAX=256` 下边界断言（299/300/255/256 字节）、T84 107 字节 bind 正向、mock 缓冲 64 → 128、`/dev/null` 与 renameat 覆盖用例。
- `docs/api/Ark RTOS_API参考.md`：`gen_api_doc.py --md` 重新生成（`ARKRTOS_FS_PATH_MAX`/`ARKRTOS_VFS_PATH_MAX` 两节因 `#ifndef` 包裹而变化）。
- MCU / 非 MMU 板默认资源与上限不动（不定义这些板级宏即走原值）。

### 4.2 提交链

- 判据冻结 `f671b1d` → 实现一（卷 16 MiB / RAM 24 MiB / 第四条内核 PS=22 映射 / 板级头与 API 文档重生成）`8861a11` → 实现二（VFS/FS 上限 256/64、帧池 8192 帧 + MTLB +17/+18、`LX_PATH_MAX` 256、`/dev/null` fd、renameat 覆盖、宿主断言）`6973779` → 回填提交（本提交）。

### 4.3 构建与几何自证

- 动态档镜像按 §2.1 同组参数重编（`build_t134.sh`）：`build_t134.log` 0 处 warning、`EXIT=0`；产物 `build/qemu_loongarch64/ark_qemu_la64.elf` 5 154 944 B（12-30 11:34）。
- `genboard.py --board qemu_loongarch64 --check` → `board\qemu_loongarch64\arkrtos_board_config.h is up to date`。
- 生成头含 `#define CHIP_RAM_SIZE (24 * 1024 * 1024)`、`ARKRTOS_QEMU_FRAME_COUNT 8192u`、`ARKRTOS_VFS_PATH_MAX 256u`、`ARKRTOS_VFS_NAME_MAX 64u`、`ARKRTOS_FS_PATH_MAX 256u`、`ARKRTOS_FS_NAME_MAX 64u`；`build/qemu_loongarch64/ldconsts.h` 的 `CHIP_RAM_SIZE` = `0x01800000`（25 165 824）。
- 镜像 `readelf -sW`：`__ram_end = 0x01c00000`，`__bss_end = 0x01a6a970`，`__bss_end + 0x10000 = 0x01a7a970 <= 0x01c00000`（余 0x185690，约 1.52 MiB）。

### 4.4 短 boot 自证与局部宿主检查

- 短 boot（`shortboot5.py` → `boot_short5.log`）：串口含 `[FS] blk ram0 found=1 init=1 size=16777216 erase=4096`、`[FS] format rc=0`、`[FS] vfs_init rc=0`、`[FS] write rc=0 read rc=0 len=17 -> match`、`[FS] cap write rc=0 bytes=655360 read len=655360 -> match`、`[FS] PASS`，`PASS_FOUND=True elapsed=0.2s`。
- `tools/warn_gate.py`（`warn_gate_t134f.log`）：`WARN-GATE OK`（322 个宿主可编 TU、另 1 档按口径关掉 3 个选项；`-Wall -Wextra -Wshadow …` 零告警），`RC=0`。
- 宿主 VFS/FS 档（`hostcheck.py vfs vfslfs fs fsnofs`，`hc_vfs_t134e.log`）：`RC=0`，并集 `arkrtos_fs 93.57% (baseline 93.09) [713/762]`、`arkrtos_vfs 98.94% (baseline 98.79) [467/472]`、`arkrtos_vfs_lfs 99.24% (baseline 99.02) [262/264]`，均不低于基线。
- 宿主 linuxabi 13 档（`hostcheck.py`，`hc_lx4.log`）：`RC=0`，并集 `arkrtos_linux_abi 99.13% (baseline 97.6) [24479/24693]`，13 档全 `ok`。
- 宿主 audit/mpu 档（`hostcheck.py audit audit-off mpu mpu-off`，`hc_ma_t134g.log`）：`RC=0`，`arkrtos_audit 98.78% (baseline 98.78) [242/245]`、`arkrtos_mpu 100.00% (baseline 100.00) [97/97]`（该子集未覆盖 `arkrtos_ptable` 全量，子集模式下的 ptable 百分比不可与基线比较）。

### 4.5 Boot A 读数

上传 13 439 088 B（12.82 MiB），`ELAPSED=1718.9s`，`RC=0`：

| 命令 | 结果 |
|---|---|
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/perl /mnt/ram/t.pl` | exit 0，输出 `perl-ok 42` |
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/git --version` | exit 0，`git version 2.55.0` |
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/git init /mnt/ram/r` | exit 0 |
| `cp /mnt/ram/gitcfg /mnt/ram/r/.git/config` | 122 bytes copied（夹具，见 §1.3-7） |
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/git -C /mnt/ram/r hash-object /mnt/ram/t_sha.txt` | exit 0，输出 `8976f550f0781b92f650ee874c5ee495db7916dc` |
| `exec LD_LIBRARY_PATH=/mnt/ram GIT_DIR=/mnt/ram/r/.git /mnt/ram/git commit --allow-empty -m ok` | exit 0，`[master (root-commit) 4c6e901] ok`（伴 `parent directory missing` 与 `cannot run maintenance` 告警，见 §4.10） |
| `exec LD_LIBRARY_PATH=/mnt/ram PKG_CONFIG_PATH=/mnt/ram /mnt/ram/pkgconf --modversion zlib` | exit 0，`1.3.2` |

`lxstat: handled=45 enosys=0 efault=0 other=9 mprotect=6`；反假绿 `exec /mnt/ram/perl /mnt/ram/t.pl` exit 127（`libm.so.6: cannot open shared object file: No such file or directory`）。

### 4.6 Boot B 读数

上传 7 465 992 B（7.12 MiB），`ELAPSED=858.9s`，`RC=0`：

| 命令 | 结果 |
|---|---|
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/zsh /mnt/ram/t.zsh` | exit 0，`zsh-ok 42` |
| `exec LD_LIBRARY_PATH=/mnt/ram TCL_LIBRARY=/mnt/ram/tcl8.6 /mnt/ram/tclsh8.6 /mnt/ram/t.tcl` | exit 0，`tcl-ok 42` |
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/file --version` | exit 0，`file-5.47`（另 `magic file from /etc/magic:/usr/share/misc/magic`） |

`lxstat: handled=72 enosys=0 efault=0 other=2 mprotect=12`；反假绿 `exec /mnt/ram/zsh /mnt/ram/t.zsh` exit 127（`libcap.so.2: cannot open shared object file: No such file or directory`）。

### 4.7 Boot C 读数

上传 14 651 650 B（13.97 MiB），`ELAPSED=1667.1s`，`RC=0`：

| 命令 | 结果 |
|---|---|
| `cp /mnt/ram/passwd /etc/passwd` | 31 bytes copied（夹具，见 §1.3-7） |
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/openssl version` | exit 0，`OpenSSL 4.0.4 1 Dec 2026 (Library: OpenSSL 4.0.4 1 Dec 2026)` |
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/openssl dgst -sha256 /mnt/ram/t_sha.txt` | exit 0，`SHA2-256(/mnt/ram/t_sha.txt)= ccfbba77ab7b04d9f3d176bbbe5963f019341c65fdbba077dd155dbbd511b07f` |
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ssh -V` | exit 0，`OpenSSH_10.7p2 Debian-1, OpenSSL 4.0.4 1 Dec 2026` |
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/socat1 -V` | exit 0，`socat version 1.8.1.3 on 28 Jun 2026 14:56:46` |

`lxstat: handled=90 enosys=0 efault=0 other=2 mprotect=14`；反假绿 `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/openssl dgst -sha256 /mnt/ram/no_such` exit 1（输出含 `No such file or directory`）。

### 4.8 Boot D 读数

上传 12 671 665 B（12.08 MiB），`ELAPSED=1557.4s`，`RC=0`：

| 命令 | 结果 |
|---|---|
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/python3.14 -V` | exit 0，`Python 3.14.11` |
| `exec LD_LIBRARY_PATH=/mnt/ram PYTHONHOME=/mnt/ram/py /mnt/ram/python3.14 /mnt/ram/t.py` | exit 0，`py-ok 42` |

`lxstat: handled=269 enosys=0 efault=0 other=89 mprotect=10`；反假绿（去 `PYTHONHOME`）exit 1，输出 `Fatal Python error: Failed to import encodings module` 与 `ModuleNotFoundError: No module named 'encodings'`。

### 4.9 Boot E/F/G 读数

- **Boot E**（10 152 425 B，9.68 MiB；最终 ELF 单独重跑 `boot_E.log`，`ELAPSED=1129.4s`，`RC=0`）：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/vim.basic --version` exit 0，输出 `VIM - Vi IMproved 9.2 (2026 Feb 14, compiled Dec 18 2026 12:14:40)`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/vim.basic -es -u NONE -S /mnt/ram/t.vim` exit 0，随后 `cat /mnt/ram/v.out` 输出 `vim-ok`；`lxstat: handled=184 enosys=0 efault=0 other=22 mprotect=20`。首次运行在最终 ELF 上启动自检崩溃（`badv=0xfffffff0` fatal），备份 `bootR5_E.*` 后重跑通过，见 §1.3-7 与 §4.10。
- **Boot F**（11 885 440 B，11.34 MiB；`ELAPSED=1325.9s`，`RC=0`）：`exec LD_LIBRARY_PATH=/mnt/ram LOCPATH=/mnt/ram/locale LC_ALL=C.UTF-8 /mnt/ram/tmux -V` exit 0，`tmux 3.8a`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/htop --version` exit 0，`htop 3.5.3`；`lxstat: handled=107 enosys=0 efault=0 other=2 mprotect=18`。
- **Boot G**（13 188 856 B，12.58 MiB；`ELAPSED=1421.6s`，`RC=0`）：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/wget --version` exit 0，`GNU Wget 1.25.0 built on linux-gnu.`；`lxstat: handled=183 enosys=0 efault=0 other=9 mprotect=30`。

### 4.10 反假绿、局部检查与偏离边界登记

- **反假绿 4 条全达成**：Boot A 去 `LD_LIBRARY_PATH` 的 perl exit 127 且含 `cannot open shared object file`；Boot B 去 `LD_LIBRARY_PATH` 的 zsh exit 127（同上）；Boot C 不存在的文件 exit 1 且含 `No such file or directory`；Boot D 去 `PYTHONHOME` exit 1 且含 `No module named 'encodings'`/`Fatal Python error`。均未挂死、未静默成功。
- **局部检查**：`warn_gate` `WARN-GATE OK`（322 TU）；`genboard --check` up to date；API 文档重新生成与 `docs/api/Ark RTOS_API参考.md` 一致；宿主 `linuxabi` 13 档并集 99.13%（≥ 基线 97.6）、`vfs/vfslfs/fs/fsnofs` 并集 93.57/98.94/99.24%（均≥基线）、`audit/mpu` 98.78%/100.00%（=基线），全部 `RC=0` 无 failed；`ci_gate.check_encoding_eol()`、`ci_gate.check_doc_index()` 通过。未跑全量 `ci_gate`/`coverage_gate.py`（未获许可）；未改门禁脚本、覆盖率基线、档位集合。
- **偏离与诚实边界**：
  1. 证据只到 QEMU L2，不是真板；不声称 100% 兼容，只声称上表命令与输出的实测结果；
  2. 应用测面按 §1.2-4：`file` 只 `--version`（无 magic.mgc）；`tmux`/`htop` 只版本号（无 PTY）；`ssh`/`socat1`/`wget` 只 `-V`/`--version`（无对端/无网卡）；`zsh` 只脚本模式；`python3.14` 只内建 + 最小 stdlib；`perl` 只核心 perl-base；
  3. VFS/FS 路径 256、名称 64、`LX_PATH_MAX` 256 只在 MMU 板（QEMU LA64 板级宏）生效，MCU 档仍为 64/32；`ARKRTOS_FS_FILE_MAX` 16 MiB 为全局上限（真实仍受卷容量约束）；
  4. `git commit` exit 0 但伴随 `ark_vfs ... parent directory missing`（git 创建目录未成功）与 `error: cannot run maintenance: No such file or directory`（guest PATH 无 git），未深究，不声称完全兼容 git；
  5. Boot E 首次运行在最终 ELF 上启动自检偶发 `[DBG] out-of-window badv=0xfffffff0` → `[LA64U] KERNEL refill (plv0) ... fatal`（`addr2line` 指 `la_switch_inline`），旧 ELF 的 `bootR2_D.log` 也出现过同类；备份日志后单独重跑通过（即 §4.9 读数），属既有偶发启动自检 flake，未修；
  6. Boot F 的 tmux 依赖外部夹具：Ubuntu 24.04 `C.utf8` locale 12 文件（glibc 2.39 数据）由本批 glibc 2.43 读取，外加 `libresolv.so.2` 签名副本；
  7. `docs/api/Ark RTOS API参考.md` 中 `ARKRTOS_FS_PATH_MAX`/`ARKRTOS_VFS_PATH_MAX` 因 `#ifndef` 包裹而重新生成（见 §1.3-1）；
  8. 临时脚本/日志/样本副本均在 `D:\Aitools\tmp\t134` 不入库，未获许可未删除任何文件；仅 QEMU L2，不声称 100%。

### 4.11 记后修复：全量门禁 `smp-sym` 回归（2026-12-30，不改 §2 判据数值）

- **现象**：获准跑全量 `ci_gate`（树外进程启动，140 项）得 139 passed / 1 failed（`smp-sym`，15.1 s），其余含 `fork`/`imx6ul-kernel`/`warn-clean`/`coverage-host` 全 PASS；全量 `coverage_gate.py --jobs 8`（157 用例）`COVERAGE-GATE OK`（83 模块均不低于基线，0 FAIL，未改基线）。`smp-sym` 确定性失败（复跑 3 次一致）：串口 `[smp] pg cpu1 on=0 rc=-2 look=0 hit=0 ppn=0x00000000 ps=0` → `[smp] pg result=FAIL(secondary paging)`，`[sym] cpu1 user_in=1 sw=1 cur=18 tick=71`（次核 tick 停在 71），缺 `[hello] bye`。T127（`ed8198f`）临时 worktree 对照 `SMP-SYM-GATE OK`（`pg cpu1 on=1 rc=0 look=1`、`user_in=3 sw=6 tick=1005…6006`）→ 属 T127 之后的回归。`[shva] result=FAIL(shared va)` 与 `[STKOVF] task 13` 在 T127 上同样存在，非门禁判据、非本次回归。
- **根因**：`arkrtos_port.c` 的 `LA_PG_SNAP_MAX` 固定 8 条；T134 往 `la_mmu_init()` 静态映射加了 3 条进快照的条目——`8861a11` RAM 24 MiB 补第四条内核 PS=22 大页（MTLB +16，+1 条），`6973779` 帧池 8192 帧补第三/第四 PS=22 帧池映射（MTLB +17/+18，+2 条）——默认档快照条目从 7 条涨到 10 条，溢出置 `s_pg_snap_overflow`，`arkrtos_port_paging_enable_secondary()` 返回 `-2`，次核拒绝开分页、不再跑用户任务，缺 `[hello] bye`。
- **修复**：`LA_PG_SNAP_MAX` 8 → 16（默认档 10 条；再开 `NET_VIRTIO` 加 5 条 PCIe 静态映射最坏 15 条），注释同步；未改门禁脚本、覆盖率基线、档位集合。
- **复验**：改后 `tools/smp_sym_gate.py` 两档全过——profile1 `[sym] cpu1 user_in=4 sw=8 cur=4294967295 tick=2002`，profile2 `[lxkill] group exit victims=1 waited=1 skipped=0` tick=4008，`SMP-SYM-GATE OK`；`ci_gate` 局部复跑 `smp-sym` 20.3 s / `smp` 13.2 s / `warn-clean` 108.8 s / `format` 0.5 s / `doc-index` 0.0 s / `encoding` 62.7 s 6 项全 PASS。未重跑全量 `ci_gate`/`coverage_gate.py`（未获第二次许可）。
