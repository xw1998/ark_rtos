# T131：发行版动态程序第六批（time / xxd / hexdump / column / rev / look / pv / dos2unix / unix2dos / figlet / flex / bison / lzop / brotli / dialog / procps / net-tools / hostname / hdparm / ethtool / traceroute / mtr）（选型与判据，起批前冻结）

日期：2026-12-28　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

用户指令「继续找著名 linux 应用测试跑我们的兼容」。
按 T119/T122/T123/T129/T130 路线，从 Debian 官方 loong64 仓库（sid）再取 **33 个著名命令行程序的原件**
（Boot A 15 个：`time`、`xxd`、`hexdump`、`column`、`rev`、`look`、`pv`、`dos2unix`、`unix2dos`、
`figlet`、`flex`、`bison`、`lzop`、`brotli`、`dialog`；Boot B 18 个：`free`、`ps`、`kill`、`uptime`、
`vmstat`、`pgrep`、`watch`、`sysctl`、`netstat`、`ifconfig`、`route`、`arp`、`hostname`、`hdparm`、
`ethtool`、`traceroute`、`mtr`、`mtr-packet`；不重编译、不改字节），连同全部 DT_NEEDED 闭包库，
分 **两个 boot（Boot A / Boot B）** 放进 T123 扩出的 12 MB 卷、在 QEMU LA64 动态档镜像上真跑，
逐程序核对输出、退出码与 `[lxstat] enosys=0`；实跑暴露的系统调用缺口按既有流程修复并补宿主断言
（不改判据数值）。

## 1. 选型

### 1.1 逐条事实（只读复核，2026-12-28）

- **上一批读数（T130）**：T130 在 12 MB 卷 / 16 MB RAM / 12 MB 窗口动态档下，Boot A 19 条正向
  命令 18 条符合（`gzip -k` 未达成）、9 条反假绿全 127；Boot B 17 条正向 10 条符合（dc/busybox/
  strace/units 全过；cpio/lz4/pigz/ed 未达成）；无实现改动，回填已推（`7f70391`）。
- **源**：`https://deb.debian.org/debian/dists/sid/main/binary-loong64/Packages.xz`
  （沿用 T130 同批 sid 索引，73 502 个官方 loong64 包）；逐包按 `Filename` 取 `.deb` 原件解出。
- **本批样本（全部 Debian 官方 loong64 包，原件 sha256 见下表）**：
  - Boot A 应用：`time_1.10-0.1`、`xxd_2:9.2.1479-2`、`bsdextrautils_2.42.4-1`（`hexdump`、
    `column`、`rev`、`look`）、`pv_1.12.7-1`、`dos2unix_7.5.7-1`（`dos2unix`、`unix2dos`）、
    `figlet_2.2.5-3.1+b1`（`figlet-figlet`）、`flex_2.6.4-8.2+b5`、`bison_2:3.8.2+dfsg-1+b3`、
    `lzop_1.04-2+b1`、`brotli_1.2.1-1`、`dialog_1.3-20260721-1`。
  - Boot B 应用：`procps_2:4.0.8-2`（`free`、`ps`、`kill`、`uptime`、`vmstat`、`pgrep`、`watch`、
    `sysctl`）、`net-tools_2.10-2+b1`（`netstat`、`ifconfig`、`route`、`arp`）、`hostname_3.25+b1`、
    `hdparm_9.65+ds-1.1+b2`、`ethtool_1:7.2-1`、`traceroute_1:2.1.6-1+b1`（`traceroute.db`）、
    `mtr-tiny_0.96-2`（`mtr`、`mtr-packet`）。
  - 依赖库（同批 Debian 官方 loong64 包）：`ld-linux-loongarch-lp64d.so.1`、`libc.so.6`、
    `libm.so.6`、`libtinfo.so.6`、`libncursesw.so.6`、`libselinux.so.1`、`libpcre2-8.so.0`、
    `libz.so.1` 沿用 T130 同批（`libc6_2.43-9_loong64.deb` 等）；本批新增：`libsmartcols.so.1`
    （`libsmartcols1_2.42.4-1`）、`libproc2.so.1`（`libproc2-1_2:4.0.8-2`）、`libsystemd.so.0`
    （`libsystemd0_259.1-1`）、`liblzo2.so.2`（`liblzo2-2_2.10-3+b1`）、`libbrotlicommon.so.1`/
    `libbrotlidec.so.1`/`libbrotlienc.so.1`（`libbrotli1_1.2.1-1`）、`libdialog.so.15`
    （`libdialog15_1.3-20260721-1`）、`libmnl.so.0`（`libmnl0_1.0.5-3+b1`）、`libjansson.so.4`
    （`libjansson4_2.14-2+b2`）。
  - **不选（如实登记，留后续）**：`file`（`libmagic-mgc` 的 `magic.mgc` 解出 **10 657 112 B**，
    单文件就占 10.2 MiB，放不下 12 MB 卷）；`sl`（`/usr/games/sl` 需 tty 动画，无非交互判据）；
    `which`（debianutils 的 `which.debianutils` 是 `#!/bin/sh` 脚本，非 ELF 动态程序）；
    `lsof`（`libtirpc`→krb5 大闭包，未收）；`procps` 其余程序（`top`/`w`/`slabtop`/`tload`/
    `pidof`/`pmap`/`pwdx`/`hugetop`/`skill` 未选）；`net-tools` 其余程序（`ipmaddr`/`iptunnel`/
    `mii-tool`/`nameif`/`plipconfig`/`rarp`/`slattach` 未选）；`openssl`/`curl`/`wget`/`rsync`/
    `gdb`/`python3`/`perl-base`/`git`/`7zip`/`binutils`/`iproute2`/`tcpdump` 与 `util-linux`
    其余程序体积或闭包未收，留后续。
- **DT_NEEDED 闭包（逐文件解析，readelf）**：
  - `time`/`xxd`/`rev`/`look`/`dos2unix`/`unix2dos`/`figlet`/`bison`：`libc.so.6`；
  - `hexdump`：`libtinfo.so.6` + `libc.so.6`；
  - `column`：`libsmartcols.so.1` + `libtinfo.so.6` + `libc.so.6`；
  - `pv`/`flex`：`libm.so.6` + `libc.so.6`；
  - `lzop`：`liblzo2.so.2` + `libc.so.6`；
  - `brotli`：`libbrotlienc.so.1` + `libbrotlidec.so.1` + `libc.so.6`（再需 `libbrotlicommon.so.1` +
    `libm.so.6`）；
  - `dialog`：`libdialog.so.15` + `libncursesw.so.6` + `libtinfo.so.6` + `libc.so.6`（`libdialog`
    再需 `libm.so.6`）；
  - `free`/`ps`/`uptime`/`vmstat`/`pgrep`：`libproc2.so.1` + `libc.so.6`（`libproc2` 再需
    `libsystemd.so.0`，`libsystemd` 再需 `libm.so.6`）；
  - `kill`/`sysctl`/`ifconfig`/`route`/`arp`/`hostname`/`hdparm`/`mtr-packet`：`libc.so.6`；
  - `watch`：`libncursesw.so.6` + `libtinfo.so.6` + `libc.so.6`；
  - `netstat`：`libselinux.so.1` + `libc.so.6`（`libselinux` 再需 `libpcre2-8.so.0`）；
  - `ethtool`：`libm.so.6` + `libmnl.so.0` + `libc.so.6`；
  - `traceroute`：`libm.so.6` + `libc.so.6`；
  - `mtr`：`libjansson.so.4` + `libncursesw.so.6` + `libtinfo.so.6` + `libm.so.6` + `libc.so.6`；
  - 以上所有程序与库均再需 `ld-linux-loongarch-lp64d.so.1`（下同）。
- **样本原件 sha256（冻结；实现时不得换文件）**：

| 文件 | 大小（B） | sha256 |
|---|---|---|
| `ld-linux-loongarch-lp64d.so.1` | 201 280 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` |
| `libc.so.6` | 1 853 352 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` |
| `libm.so.6` | 788 344 | `62b896e0f0149d12cdb0513cb6aff93c204ad71f40d772da81f0786380742571` |
| `libtinfo.so.6` | 265 360 | `5e048fa5b62ecc66624da856880f16d253887b86f63c16cbba63cecbdd2569bb` |
| `libncursesw.so.6` | 263 976 | `6cfc75c0dcdfb17c15a4e1acaec34b7e0b88a9c9a593e2e51fcfe5aeea807b30` |
| `libselinux.so.1` | 264 264 | `898ca3f949353ae65232dda9c9f6df97d1fb0e996f60c31d4be23dc9f480fb77` |
| `libpcre2-8.so.0` | 788 960 | `9ccedd73c1df5f8edead9782830ef1bd7b1c3557ede65fc0efe09f8694434b91` |
| `libz.so.1` | 133 408 | `1a623de7a0b86365fb5eef5b53945f643512b300c7afb8d680d9690f6e65e1b5` |
| `libsmartcols.so.1` | 395 280 | `8bb12bc1db7f1c219059e470ad2eb6b275b5eff0651607c3bbac2845ac13fc32` |
| `libproc2.so.1` | 264 624 | `b839314ed2b1a6a1c30bd5fcc20e0ed09752b471902bd9c6ff1e0937f4325b0a` |
| `libsystemd.so.0` | 1 447 384 | `3e80056fc7efdf42a040c2ff167918e39468df75b9917aa0a97cd36a4838d344` |
| `liblzo2.so.2` | 198 360 | `e1c928efb87635eb1bce498065e9cc7404934aced8b9cdeded9d32c747d2ea12` |
| `libbrotlicommon.so.1` | 198 488 | `1632ba00a550ec6693da2e4a722bf9f74b24c98534888edec999884b17cc1545` |
| `libbrotlidec.so.1` | 67 392 | `d4c496f6c1b16d61c68f9c1f5a762e9618bb7efafdd4e465ef4d19aeedb795d9` |
| `libbrotlienc.so.1` | 723 376 | `61b9b0801be35da0524bbbe32aba914ef3381bc597b75ef506e3dc57e03de23e` |
| `libdialog.so.15` | 274 920 | `ff591ad3070b4e3101e1e19ef73493cc29841f18e388c87fd91c514b9ee680e2` |
| `libmnl.so.0` | 67 368 | `4c9f8f68f93108a27f64eac6a10ee1e56eef299fa7b1932a85c5a1c68c391baf` |
| `libjansson.so.4` | 133 064 | `180c365cfdadf53b15a2f29f6dec36278e3b504c6a349580e44d651dd40be2ab` |
| `time` | 67 944 | `6e44a18e1b99198eaa9fd11934278a10dbd64e1f7a786b04a8fe22b942eecf59` |
| `xxd` | 67 528 | `f317cfca85cb17a5a716f1a307fcbbcb1053af1003831bf9629c58c93dc2faf8` |
| `hexdump` | 133 144 | `23d5fa9c089e637c4baf6751d4f282c009b2f8e52b4e06ea569e1a564d162c7c` |
| `column` | 133 136 | `9ef1e750c2e95d4d5fa83a58a11a8e37b7737e710ddcb40faa9b93d2cfaa62f9` |
| `rev` | 67 520 | `2ce8b91a2fc4038239c60ac1bfb55aa366f7d53f10b752fb49e5516e0f356dc6` |
| `look` | 67 520 | `a02b9abec6a30b4e29806a9f9e7663eee6f8674972a63e4f9678d1e1377e7b64` |
| `pv` | 202 824 | `1115607b351963bd0bd93a225ccc4429f03d57df1daacfa582fb6a03d4186974` |
| `dos2unix` | 75 800 | `872ac451e0580642598a5d2c354f08d0e0e75b62382550cbf47597d76824c5eb` |
| `unix2dos` | 75 800 | `c40461f37446a37224621d442b53734dafb087a387ddab23777d39c757461dc1` |
| `figlet-figlet` | 67 648 | `07c4297d1ab3d8cbfc3c34c95eaf43f308a9eee506c0e14ad40d4f40f38f23d4` |
| `flex` | 496 128 | `748b18b7d0ff5b253d13b197e3e2db8640639d48d799978c4203ab3f3ed5b11a` |
| `bison` | 659 848 | `66bde8dca7ef900c5d0b6dea61dbc6d3aafc83e71be76fae18447d5bda20047f` |
| `lzop` | 133 296 | `36089f19a952d02a0edd2f54e354aa5e8824d80c5b8ebac9b27e62ade17b1fbc` |
| `brotli` | 67 840 | `c33520ac4c893847de170ffd73075fc22dc08b049dc27571f83a5b35c895f446` |
| `dialog` | 68 272 | `e3a9d587165101bbc2cc199b431bdcfd92fbdf2f5de77a770135c6f14d5e0e85` |
| `free` | 67 600 | `91e844e2963868c1a671eca960a419f028af1d34573b948bc823de00037261dc` |
| `ps` | 199 408 | `2e4bc8dd1b2b7a4a531037e370110e229f9e5707fface475f30d72bbb01ba1d8` |
| `kill` | 67 600 | `aa038f6534754e5b0a1ff13477f975b2594d343006361106ca65c76f6d142587` |
| `uptime` | 67 600 | `f44e138df625f29c1c1edc8042e9b187ee8a34bbe7e06de3eed217308942592c` |
| `vmstat` | 68 512 | `c2060cbe84b279f475cecb357a64ee71ee62b40dde0a5c6544070644b1a0ef96` |
| `pgrep` | 67 768 | `94197ba68daaac5e2e67c7cbd60c97cf832a4be05254107d4897bb17bc15c976` |
| `watch` | 67 712 | `f80b0426b880bb68d807de7f6197ab82b66defe67f3daa9eb8fece135727b6a9` |
| `sysctl` | 67 720 | `bfa9933fd0c1c66d18865646cdbfa15c491dd5483f1645c4be89934be76d8c78` |
| `netstat` | 204 032 | `f4767f40862fdcef0c9cd9ae464b1c4220c6b87f62073f7656d85529ff27c919` |
| `ifconfig` | 136 784 | `4b2794048de9d894792d75a9e980dc2157e422ee474c310b86668d18ef93eb40` |
| `route` | 70 520 | `a52927d95c6aa313f5137e0eb7f69df4975554e7e94630a928c49a4db7ecf11c` |
| `arp` | 71 384 | `a88055df94f72f3e70bf4c866872471ac8143c24db3e1a642a9888ca9c38dec6` |
| `hostname` | 67 440 | `795315ca943d5232303f21430c26bbb4bbb8b1dcd2450080e510f7b557f9814a` |
| `hdparm` | 200 712 | `c9d7979b5cf1bbec70c295cc4f8173912ce6b60a8abe01212a184b939ab9d941` |
| `ethtool` | 1 052 880 | `9db7c1f3c8adb1ea5f024e8708454c9de57ff8dcdded5f982ae88b260ade7554` |
| `traceroute.db` | 138 008 | `b544f1ede9b246e49e210da133eab9206cc5fc75d6a677144e84cf4d35fb100e` |
| `mtr` | 149 664 | `346c5a479192462622a991c189af143944f1b11b19aa2f15aac068d049e2a8d2` |
| `mtr-packet` | 67 528 | `3b9894aeac1bc8100c79733f2a7548716a525255809b97af097c2fac1d3a1c40` |
| `standard.flf` | 28 335 | `5bb2c59267559c141cf440884cef9b24ef2ddb7466f1bb2a8cf074b67d727bfe` |

  合计 **13 574 655 B**（33 个程序 + 18 个库 + `standard.flf` 1 个字体夹具）；另有 `m4`
  （265 512 B 签名副本）沿用 T130 样本（原件 `m4_1.4.21-1`，sha256 见 T130 §1.1）。
- **boot 分组与容量预算（12 MB 卷沿用 T123，不改板级几何）**：
  - **Boot A（文本/编码/开发/压缩/终端，15 应用）**：应用 15 个（`time`、`xxd`、`hexdump`、
    `column`、`rev`、`look`、`pv`、`dos2unix`、`unix2dos`、`figlet`、`flex`、`bison`、`lzop`、
    `brotli`、`dialog`，2 384 248 B）+ 库 11 个 `ld`/`libc`/`libm`/`libtinfo`/`libncursesw`/
    `libsmartcols`/`liblzo2`/`libbrotlicommon`/`libbrotlidec`/`libbrotlienc`/`libdialog`
    （5 230 128 B）= 7 614 376 B，签名副本 26 个共 7 615 208 B；加 T130 签名副本 `m4`
    （265 512 B）与夹具 9 个（`lines.txt` 20、`sorted.txt` 20、`cols.txt` 18、`crlf.txt` 6、
    `t_lzo.txt` 7、`t_br.txt` 6、`simple.l` 48、`calc.y` 15、`standard.flf` 28 335）共
    **7 909 195 B ≈ 7.54 MiB**。
  - **Boot B（系统/网络/进程/调试，18 程序）**：程序 18 个（`free`、`ps`、`kill`、`uptime`、
    `vmstat`、`pgrep`、`watch`、`sysctl`、`netstat`、`ifconfig`、`route`、`arp`、`hostname`、
    `hdparm`、`ethtool`、`traceroute`、`mtr`、`mtr-packet`，2 832 872 B）+ 库 11 个 `ld`/`libc`/
    `libm`/`libtinfo`/`libncursesw`/`libselinux`/`libpcre2-8`/`libproc2`/`libsystemd`/`libmnl`/
    `libjansson`（6 337 976 B）= 9 170 848 B，签名副本 29 个共 9 171 776 B；加夹具 8 个
    （`lines.txt`、`sorted.txt`、`cols.txt`、`crlf.txt`、`t_lzo.txt`、`t_br.txt`、`t_lz.txt`、
    `t_pg.txt`，共 92 B）共 **9 171 868 B ≈ 8.75 MiB**（低于 T129 已实测成功 9.18 MiB，安全）。
  - 两个 boot 分别上传、分别 re-format 卷（`blk ram0` 每次启动重建）。
- **动态档几何（沿用 T123/T129/T130，只在构建参数覆盖，不改板级默认）**：`WIN_VA=0x120000000`、
  `ARKRTOS_QEMU_APP_SIZE=0xC00000u`、`ARKRTOS_ELF_INTERP_BASE = (窗口基址 + 0x00280000u)`、
  `ARKRTOS_ELF_INTERP_SIZE=0x80000u`、`ARKRTOS_ELF_INTERP_ROOT="/mnt/ram"`；`ARKRTOS_USE_DYNLOAD=1`
  `ARKRTOS_LINUX_ABI_SYSSTAT=1` `ARKRTOS_USE_PAGING_FILEMAP=1` `ARKRTOS_USE_PAGING_DEMAND=1`
  `ARKRTOS_USE_LINUX_SCHED=1` `ARKRTOS_USE_LWIP=1` `ARKRTOS_USE_LINUX_SOCKET=1`。Boot B 最大库
  常驻约 6.3 MB < 库/堆区 8.75 MB。
- **夹具文件（宿主生成，放进卷根）**：`lines.txt`（20 B，`banana`/`apple`/`cherry`）、
  `sorted.txt`（20 B，`apple`/`banana`/`cherry`，已排序）、`cols.txt`（18 B，`a 1`/`bb 22`/
  `ccc 333`）、`crlf.txt`（6 B，`a\r\nb\r\n`）、`t_lzo.txt`（7 B，`lzo-ok`）、`t_br.txt`（6 B，
  `br-ok`）、`t_lz.txt`（7 B，`lz4-ok`）、`t_pg.txt`（8 B，`pigz-ok`）、`simple.l`（48 B，最小
  flex 规则）、`calc.y`（15 B，最小 bison 语法）、`standard.flf`（28 335 B，figlet 标准字体，
  来自 `figlet_2.2.5-3.1+b1` 的 `/usr/share/figlet/standard.flf`）。
- **bison pkgdata（勘误补记，上传到 `/mnt/ram/bpkg/`）**：bison 3.8.2 的骨架与 m4sugar 宏
  不再编进二进制，须放数据目录：5 个文件来自 `bison_2:3.8.2+dfsg-1+b3` 的 `/usr/share/bison`：
  `m4sugar/m4sugar.m4`（123 136 B）、`m4sugar/foreach.m4`（14 761 B）、`skeletons/yacc.c`
  （74 996 B）、`skeletons/c.m4`（34 544 B）、`skeletons/c-like.m4`（2 565 B），共 250 002 B；
  上传前 `mkdir /mnt/ram/bpkg`、`/mnt/ram/bpkg/m4sugar`、`/mnt/ram/bpkg/skeletons`，目录名用
  `bpkg` 而不用 `bison`（littlefs 同目录不能既有同名文件又有子目录）。Boot A 实际上传 41 项
  （27 个签名副本 + 9 个夹具 + 5 个 pkgdata，约 7.78 MiB）；Boot B 实际上传 37 项
  （29 个签名副本 + 8 个夹具）。
- **环境事实（已只读核对源码）**：ushell `exec` 支持多个前导 `KEY=VALUE`（`kernelsrc/shell/
  arkrtos_shell_mod.c` 的用法行 `exec KEY=VALUE ... <path> [args...]`），故 `bison` 可经
  `exec LD_LIBRARY_PATH=/mnt/ram BISON_PKGDATADIR=/mnt/ram/bpkg M4=/mnt/ram/m4
  /mnt/ram/bison ...` 注入 `BISON_PKGDATADIR` 与 `M4`；`exec` 一次最多 8 个 token（含
  `exec` 自身，`ARK_SHELL_MAX_ARGS`），串口行缓冲 `ARK_SHELL_LINE_SIZE=128`，§2 所有命令
  均 ≤ 125 B 且 ≤ 8 token；`uname` 的 nodename 在未设主机名时默认
  `"arkrtos"`（`kernelsrc/src/arkrtos_linux_abi.c` 的 `s_lx_hostname` 分支），故 `hostname`
  无参输出 `arkrtos`；VFS 根只有 `/tmp`、`/etc`、`/home`、`/mnt`、`/media`（`kernelsrc/src/
  arkrtos_vfs.c`），**没有 `/proc`**，依赖 `/proc` 的 procps 实跑功能（`free`/`ps`/`uptime`/
  `vmstat`/`pgrep`）只作为非判据观测项登记 §4。
- **为什么这些程序能暴露新缺口**：`time` 走 `fork`/`execve`/`wait4`/`getrusage` 与计时；
  `xxd`/`hexdump`/`column`/`rev`/`look`/`pv`/`figlet`/`lzop`/`brotli` 走 `openat`/`read`/
  `write`/`fstat`/`mmap` 与终端探测（`libtinfo`/`libsmartcols`/`libncursesw`）；`dos2unix`/
  `unix2dos` 走读写与 `rename`/`utime`/`chmod` 类调用；`flex`/`bison` 走 `mkstemp`/`rename`/
  `fork`+`execve`+`pipe`（bison 调 m4）；`dialog` 走 `libdialog`/ncurses 初始化与 `--version`
  路径；`procps` 走 `libproc2`/`libsystemd` 初始化与 `/proc` 读取；`net-tools`/`ethtool`/`mtr`
  走 `socket`/`ioctl`/`netlink` 探测；`traceroute` 走 `socket`/`setsockopt`；`hostname` 走
  `uname`/`gethostname`；`hdparm` 走 `openat`/`ioctl`。逐程序实跑后若 `enosys` 非 0，按 §2 判据
  修实现（不改判据数值）。

### 1.2 诚实边界

1. **改动范围**：本批不改板级存储几何（卷 12 MB / RAM 16 MB 沿用 T123），不改板级默认
   动态档几何；实跑暴露的 syscall 缺口改 `kernelsrc/src/arkrtos_linux_abi.c` 与
   `kernelsrc/tests/test_linux_abi_host.c`（及暴露的其它实现文件）。文档：本判据、
   `docs/README.md`/`docs/README.en.md` 索引、`docs/已知限制.md`/`.en.md`、
   `docs/Linux二进制100%兼容-口径与路线图.md` 1 行、`docs/欠账盘点.md`（blob 法）。
   不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`、不改档位集合。
2. **不改冻结判据数值**：T105–T130 及其他既有文档 §2 原文不动；本批只按 §4 回填读数；
   不删/放宽既有断言；不造桩伪造端口返回。
3. **不改发行版二进制**：不 `patchelf`、不改任何字节；`ARKRTOS_USE_EXEC_SIGN=1` 由板级
   无条件打开，样本走 `tools/sign_payload.py sign` 生成的临时签名副本（尾部 +32 B，原件
   未改），签名副本 sha256 在 §4.2 登记。
4. **不改动态档默认几何**：板级默认 4 MB 窗口 / 1 MB INTERP / `genboard.py` 默认 alias
   不动；12 MB 窗口与 2.5 MB / 512 KB 布局只在 T131 动态档构建的 `EXTRA_CFLAGS` 里覆盖。
5. **不改门禁脚本与基线**；本批不新增 `tools/realbin_*` 入库脚本（局部读数用临时探针
   驱动，不入库、不提交）。
6. **只 QEMU，不声称真机**；QEMU 是 L2 证据。
7. **不声称 100%**：本批只证明「33 个 Debian 动态程序在各自 boot 跑出正确输出/退出码 +
   零 `-ENOSYS`」，不等于发行版全量软件兼容；`dialog` 只验证 `--version`（无 tty 交互）；
   `procps` 的 `free`/`ps`/`uptime`/`vmstat`/`pgrep`/`watch`/`sysctl` 与 `kill` 正向判据只验证
   `--version` 与 `kill -l`（不读 `/proc`），实跑读 `/proc` 作为非判据观测项登记 §4；
   `mtr-packet` 无命令行版本选项，只有反假绿装载判据、无正向命令；`net-tools`/`ethtool`/
   `traceroute`/`mtr` 只验证版本/帮助路径（`netstat -r`/`ifconfig -a` 实跑作为非判据观测）；
   `time` 只验证 `--version` 与一次 `-f` 包裹子进程；`flex`/`bison` 只验证生成一个 C 文件；
   `lzop`/`brotli` 只验证单文件压缩/解压；`figlet` 只验证 `standard.flf` 渲染一次；
   `dos2unix`/`unix2dos` 只验证 `-n` 转换一次；`column`/`rev`/`look`/`pv`/`xxd`/`hexdump`
   只验证单文件输出。
8. **用户 WIP 保护**：工作区既有未提交改动与未跟踪残留原样保留，`docs/欠账盘点.md` 走
   blob 法；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`。
9. **全量门禁权限**：本批只跑局部检查（改动文件告警门禁、相关宿主测试、编码/换行/索引检查、
   必要时的既有 QEMU 端口门禁）；全量 `ci_gate` / `coverage_gate.py` 全模块门禁仍未跑
   （须用户明确确认）。
10. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文
    （README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制/本判据 LF。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **Boot A / Boot B 几何自证**，动态档镜像（`WIN_VA=0x120000000`、12 MB 窗口、
   `ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、`ARKRTOS_ELF_INTERP_SIZE = 0x80000`、
   `ARKRTOS_USE_DYNLOAD=1`、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、`ARKRTOS_USE_PAGING_FILEMAP=1`、
   `ARKRTOS_USE_PAGING_DEMAND=1`、`ARKRTOS_USE_LINUX_SCHED=1`、`ARKRTOS_USE_LWIP=1`、
   `ARKRTOS_USE_LINUX_SOCKET=1`、`INTERP_ROOT` 指卷根）：串口含
   `[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、`[FS] format rc=0`、
   `[FS] vfs_init rc=0 mount rc=0`；Boot A 上传后 `ls /mnt/ram` 含 `time`、`xxd`、`hexdump`、
   `column`、`rev`、`look`、`pv`、`dos2unix`、`unix2dos`、`figlet`、`flex`、`bison`、`lzop`、
   `brotli`、`dialog`、`m4`、`libc.so.6`、`libm.so.6`、`libtinfo.so.6`、`libncursesw.so.6`、
   `libsmartcols.so.1`、`liblzo2.so.2`、`libbrotlicommon.so.1`、`libbrotlidec.so.1`、
   `libbrotlienc.so.1`、`libdialog.so.15`、`standard.flf`、`lib64`，`ls /mnt/ram/lib64` 含
   `ld-linux-loongarch-lp64d.so.1`；Boot B 上传后 `ls /mnt/ram` 含 `free`、`ps`、`kill`、
   `uptime`、`vmstat`、`pgrep`、`watch`、`sysctl`、`netstat`、`ifconfig`、`route`、`arp`、
   `hostname`、`hdparm`、`ethtool`、`traceroute`、`mtr`、`mtr-packet`、`libc.so.6`、
   `libm.so.6`、`libtinfo.so.6`、`libncursesw.so.6`、`libselinux.so.1`、`libpcre2-8.so.0`、
   `libproc2.so.1`、`libsystemd.so.0`、`libmnl.so.0`、`libjansson.so.4`、`lib64`，
   `ls /mnt/ram/lib64` 同上；串口各 boot 全部 `PUT-END` 完成且 `fs put: ok` 计数与上传数一致。
2. **Boot A · 文本/编码/开发/压缩/终端（每程序至少一条正向命令；除注明外每条须退出码 0、
   `enosys=0`、`efault=0`、`handled ≥ 10`）**：
   - `time`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/time --version` → 输出含 `GNU time`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/time -f elapsed=%e /mnt/ram/xxd
     /mnt/ram/lines.txt` → 输出含 `elapsed=` 与 `6261 6e61`（勘误：原判据带 `-l 4` 使命令
     达 9 token、超过 ushell `exec` 8 token 上限被拒，去掉后 xxd 默认 16 字节/行，首行
     `00000000: 6261 6e61 6e61 0a61 7070 6c65 0a63 6865  banana.apple.che` 仍含 `6261 6e61`）。
   - `xxd`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/xxd -l 4 /mnt/ram/lines.txt` → 输出含
     `6261 6e61`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/xxd -p /mnt/ram/lines.txt` → 输出含
     `62616e616e610a`。
   - `hexdump`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/hexdump -C /mnt/ram/lines.txt` → 输出
     含 `62 61 6e 61 6e 61` 与 `|banana.apple.che|`。
   - `column`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/column -t /mnt/ram/cols.txt` → 输出含
     `ccc  333` 与 `bb   22`。
   - `rev`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/rev /mnt/ram/lines.txt` → 输出含 `ananab`、
     `elppa`、`yrrehc`。
   - `look`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/look app /mnt/ram/sorted.txt` → 输出含
     `apple`。
   - `pv`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/pv --version` → 输出含 `1.12.7`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/pv -q /mnt/ram/lines.txt` → 输出含 `banana`、
     `apple`、`cherry`。
   - `dos2unix`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/dos2unix -n /mnt/ram/crlf.txt
     /mnt/ram/lf.txt` → 退出码 0、输出含 `converting file`；随后 `exec LD_LIBRARY_PATH=/mnt/ram
     /mnt/ram/xxd -p /mnt/ram/lf.txt` → 输出含 `610a620a`。
   - `unix2dos`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/unix2dos -n /mnt/ram/lines.txt
     /mnt/ram/dos.txt` → 退出码 0、输出含 `converting file`；随后 `exec LD_LIBRARY_PATH=/mnt/ram
     /mnt/ram/xxd -l 8 /mnt/ram/dos.txt` → 输出含 `0d0a`。
   - `figlet`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/figlet -f /mnt/ram/standard.flf hi` →
     输出含 `| |__` 与 `(_)`。
   - `flex`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/flex --version` → 输出含 `2.6.4`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/flex -o /mnt/ram/lex.c /mnt/ram/simple.l` → 退出码 0，
     随后 `ls /mnt/ram` 含 `lex.c`。
   - `bison`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bison --version` → 输出含
     `bison (GNU Bison) 3.8.2`；`exec LD_LIBRARY_PATH=/mnt/ram BISON_PKGDATADIR=/mnt/ram/bpkg
     M4=/mnt/ram/m4 /mnt/ram/bison -o /mnt/ram/calc.c /mnt/ram/calc.y` → 退出码 0，随后
     `ls /mnt/ram` 含 `calc.c`（勘误：bison 3.8.2 起 pkgdata 目录须经 `BISON_PKGDATADIR`
     指向，否则找不到 `m4sugar.m4` 与 skeletons；5 个数据文件见 §1.1）。
   - `lzop`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lzop -V` → 输出含 `1.04`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lzop -k /mnt/ram/t_lzo.txt` → 退出码 0（生成
     `t_lzo.txt.lzo`）；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lzop -dc /mnt/ram/t_lzo.txt.lzo`
     → 输出含 `lzo-ok`。
   - `brotli`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/brotli --version` → 输出含 `1.2.1`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/brotli -o /mnt/ram/t_br.br /mnt/ram/t_br.txt` →
     退出码 0；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/brotli -dc /mnt/ram/t_br.br` → 输出含
     `br-ok`。
   - `dialog`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/dialog --version` → 输出含 `Version:`。
3. **Boot B · 系统/网络/进程/调试（每程序至少一条正向命令；`mtr-packet` 无命令行版本选项，
   只做 §2.4 反假绿；除注明外每条须退出码 0、`enosys=0`、`efault=0`、`handled ≥ 10`）**：
   - `procps`（`--version` 输出均含 `procps-ng 4.0.8`）：`free --version`、`ps --version`、
     `uptime --version`、`vmstat --version`、`pgrep --version`、`watch --version`、
     `sysctl --version`（各 `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/<prog> --version`）；
     `kill`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/kill -l` → 输出含 `TERM` 与 `KILL`。
   - `net-tools`（输出均含 `net-tools 2.10`）：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/netstat
     -V`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ifconfig --version`；`exec
     LD_LIBRARY_PATH=/mnt/ram /mnt/ram/route -V`；`exec LD_LIBRARY_PATH=/mnt/ram
     /mnt/ram/arp -V`。
   - `hostname`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/hostname --version` → 输出含 `3.25`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/hostname` → 输出 `arkrtos`。
   - `hdparm`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/hdparm -V` → 输出含 `v9.65`。
   - `ethtool`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ethtool --version` → 输出含
     `ethtool version 7.2`。
   - `traceroute`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/traceroute -V` → 输出含
     `Modern traceroute for Linux, version 2.1.6`。
   - `mtr`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/mtr --version` → 输出含 `mtr 0.96`。
4. **反假绿（通用）**：Boot A 15 个程序、Boot B 18 个程序各一条去掉 `LD_LIBRARY_PATH` 的
   `exec /mnt/ram/<prog> ...` 必须 `exit code 127`（按实测登记先缺哪个库），不得静默成功、
   不得挂死；不删/放宽既有断言；不新增桩或伪造端口返回；不改 `tools/coverage_gate.py`、
   `tools/coverage_baseline.json`、不改档位集合；临时副本/探针脚本/日志不入主工作区或提交。
5. **不回归（局部）**：若实跑暴露缺口有实现改动，则改动文件按 `tools/warn_gate.py`
   **0 Warning**（`WARN-GATE OK`）；宿主 `linuxabi`/`linuxabifork`/`linuxabifutex` 档
   `0 failed`（条数只增不减）；`tools/kconfig/genboard.py --board qemu_loongarch64 --check`
   通过；改动/新增文档过 `ci_gate.check_encoding_eol()` 与 `check_doc_index()`。若无实现
   改动则如实登记「仅样本/判据/回填」。
6. **提交流程**：冻结提交只含本判据 + 两个 README 索引；实现提交（如有）只含实现/测试；
   回填提交含 §4 + 已知限制 zh/en + 路线图 1 行 + 欠账盘点（blob 法）；逐文件
   `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实跑：临时签名副本与夹具（不入库、不提交），Boot A / Boot B 两次 QEMU LA64 动态档
  会话读数；实跑暴露的 syscall 缺口修复 + 宿主断言（如无缺口则如实登记）。
- 局部验证读数（临时探针，不提交）：动态档镜像构建（0 Warning、几何自证）、两个 boot
  QEMU 实跑读数、反假绿读数、宿主测试与告警检查、编码/换行/索引检查。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/Linux二进制100%兼容-口径与路线图.md`
  （CRLF）；`docs/欠账盘点.md`（blob 法）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现改动

实跑暴露三个 syscall/内核缺口并修复（提交 `17ef63b`，5 文件：`arkrtos_task.h`、`arkrtos_port.c`（LA64）、`arkrtos_linux_abi.c`、`arkrtos_task.c`、`test_linux_abi_host.c`）：

- **`gettid(178)` 恒可用**：无线程档下原走 ENOSYS 分支，abort/tgkill 路径拿到 -38；改为恒回当前任务号；
- **brk/mmap 游标分离**：原共用一条堆游标，brk 长过已 mmap 段会被拒、munmap 会回退 break（`brotli` 因此 `free(): invalid size` 堆损坏）；拆成 `s_brk_cur` 与 `s_mmap_barrier`，mmap 起址取 `max(游标, break)`；
- **动态 ELF 用户任务故障按信号终止**：用户任务（`is_priv == 0`）异常原走「重建栈帧重启」，ld.so 入口在已重定位内存上重跑，把内核拖进 refill fatal；改为按 Linux 语义终止并记信号号，新增 `arkrtos_cpu_fault_kill_sig(fault_type, sig)`，LA 端口按 `ESTAT.ECODE` 映射（IPE→4 SIGILL、BRK→5 SIGTRAP、其余→11 SIGSEGV），`arkrtos_cpu_fault_handler` 对非特权任务默认 11；
- **宿主断言**：`test_linux_abi_host.c` 改正 3 条（brk/mmap 游标语义）+ 新增 2 条（brk 不得越过已 mmap 段、mmap 起址取 max），条数只增不减。

8 KB 默认档镜像下重跑暴露 shell 装载链打穿 8 KB 栈（`[STK]`），另做降栈改动（提交 `ced0477`，3 文件：`ark_shell_eval.c`、`arkrtos_shell_mod.c`、`arkrtos_elf.c`）：

- `ark_shell_eval.c`：求值/执行数组（`s_eval_toks`、`s_run_pipes`、`s_run_skip`、`s_stage_argv`、`s_stage_xargv`）改文件作用域静态数组，函数改用指针；`-fstack-usage` 单 TU 实测 `ark_shell_eval_line` 448→64 B、`run_command` 752→432 B；
- `arkrtos_shell_mod.c`：`cmd_exec` 的 `envp[SHELL_EXEC_MAX_ENVS]` 改 `static`（128 B）；
- `arkrtos_elf.c`：`elf_verify_signature` 的 512 B 缓冲缩为 128 B（`-fstack-usage` 单 TU `elf_load` 1488→1296 B）。

效果（同镜像短探针）：exec 链所在任务（任务 14）栈 fill 峰值 6636→5468 B（8192 的 66%，其中 exec 前 3516 B），修复前偶发 8076 B；3 次连续 `exec` 成功、`[STK]` 不再出现；未改 `ARKRTOS_SHELL_STACK_SIZE`、未改门禁脚本。

判据勘误（提交 `175add4`，只改本判据，不改 §2 判据数值）：`time` 包裹命令去 `-l 4`（exec 后 9 token 超 ushell `exec` 8 token 上限被拒）、`bison` 命令注入 `BISON_PKGDATADIR=/mnt/ram/bpkg`、§1.1 补 bison pkgdata 5 文件与 exec token 上限、上传数改为实际 41/37 项。

### 4.2 提交链

- 判据冻结 `2517669` → 实现 `17ef63b` → 实现（栈）`ced0477` → 判据勘误 `175add4` → 回填（本提交）。

### 4.3 构建与几何自证

- 动态档镜像（含 `ced0477` 三文件栈降改动）重新构建：0 warning、`EXIT=0`，ELF 6 261 800 B。
- 几何自证（同参数短 boot）：`[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、`[FS] format rc=0`、`[FS] vfs_init rc=0` + `vfs:547 volume ram0 mounted at /mnt/ram`（`mount rc=0 mounts=4`）、`[FS] PASS`。
- 上传：Boot A `PUT-BEGIN`/`PUT-END` 41 对、Boot B 37 对；串口只留存最后一次 `fs put: ok`（Boot A `2565 bytes in /bpkg/skeletons/c-like.m4`、Boot B `8 bytes in /t_pg.txt`），逐条 `fs put: ok` 计数无法从留存串口核对（如实登记）。
- `ls /mnt/ram`：Boot A 58 entries，含 §1.1 全部 27 个签名副本（15 程序 + `m4` + 闭包库）、9 个夹具、`bpkg` 目录及 `standard.flf`、`lib64`；Boot B 56 entries，含 18 程序（`mtr-packet` 在内）、闭包库、8 个夹具与 `lib64`；两 boot `ls /mnt/ram/lib64` 均只有 `ld-linux-loongarch-lp64d.so.1`（201312 B）1 entry。
- 两 boot 串口日志均无 `[STK]` 栈告警（`grep STK` 只命中 `kill -l` 输出里的 `STKFLT` 信号名）。

### 4.4 Boot A 读数（文本/编码/开发/压缩/终端，26 条正向 + 15 条反假绿）

| 命令（`LD_LIBRARY_PATH=/mnt/ram`，前缀省略） | 退出码 | handled | enosys / efault | 输出核对 |
|---|---|---|---|---|
| `time --version` | 0 | 27 | 0 / 0 | `time (GNU Time) 1.10` |
| `time -f elapsed=%e /mnt/ram/xxd /mnt/ram/lines.txt` | 0 | 80 | 0 / 0 | `00000000: 6261 6e61 6e61 0a61 7070 6c65 0a63 6865  banana.apple.che`、`00000010: 7272 790a ... rry.`、`elapsed=0.01` |
| `xxd -l 4 /mnt/ram/lines.txt` | 0 | 34 | 0 / 0 | `00000000: 6261 6e61  bana` |
| `xxd -p /mnt/ram/lines.txt` | 0 | 33 | 0 / 0 | `62616e616e610a6170706c650a6368657272790a` |
| `hexdump -C /mnt/ram/lines.txt` | 0 | 49 | 0 / 0 | `62 61 6e 61 6e 61 ...` 与 `|banana.apple.che|` |
| `column -t /mnt/ram/cols.txt` | 0 | 61 | 0 / 0 | `a    1` / `bb   22` / `ccc  333` |
| `rev /mnt/ram/lines.txt` | 0 | 38 | 0 / 0 | `ananab` / `elppa` / `yrrehc` |
| `look app /mnt/ram/sorted.txt` | 0 | 34 | 0 / 0 | `apple` |
| `pv --version` | 0 | 38 | 0 / 0 | `pv 1.12.7` |
| `pv -q /mnt/ram/lines.txt` | 0 | 103 | 0 / 0 | `banana` / `apple` / `cherry` |
| `dos2unix -n /mnt/ram/crlf.txt /mnt/ram/lf.txt` | 38（未达成） | 47 | 0 / 0 | `dos2unix: Failed to change the permissions of temporary output file /mnt/ram/d2utmpSsWdDu: Function not implemented` / `dos2unix: problems converting file /mnt/ram/crlf.txt to file /mnt/ram/lf.txt`；`lf.txt` 未生成 |
| `xxd -p /mnt/ram/lf.txt` | 2（连带未达成） | 27 | 0 / 0 | `xxd: /mnt/ram/lf.txt: No such file or directory` |
| `unix2dos -n /mnt/ram/lines.txt /mnt/ram/dos.txt` | 38（未达成） | 47 | 0 / 0 | 同上，临时输出文件 `/mnt/ram/d2utmpnkSMCG`；`dos.txt` 未生成 |
| `xxd -l 8 /mnt/ram/dos.txt` | 2（连带未达成） | 27 | 0 / 0 | `xxd: /mnt/ram/dos.txt: No such file or directory` |
| `figlet -f /mnt/ram/standard.flf hi` | 0 | 38 | 0 / 0 | `_     _` / `| |__ (_)` 等 |
| `flex --version` | 0 | 39 | 0 / 0 | `flex 2.6.4` |
| `flex -o /mnt/ram/lex.c /mnt/ram/simple.l` | 1（未达成） | 67 | 0 / 0 | `/mnt/ram/flex: fork failed`；负返回 `clone(220) ret -11`（EAGAIN）、`wait4 ret -10`、`lseek ret -29`；`lex.c` 未生成 |
| `bison --version` | 0 | 31 | 0 / 0 | `bison (GNU Bison) 3.8.2` |
| `BISON_PKGDATADIR=/mnt/ram/bpkg M4=/mnt/ram/m4 bison -o /mnt/ram/calc.c /mnt/ram/calc.y` | 1（未达成） | 70 | 0 / 0 | `/mnt/ram/bison: m4 subprocess failed: Invalid argument`；负返回 `clone3(435) ret -22`、`clone(220) ret -22 arg 00004111`（CLONE_VFORK\|CLONE_VM）；`calc.c` 未生成 |
| `lzop -V` | 0 | 44 | 0 / 0 | `lzop v1.04` |
| `lzop -k /mnt/ram/t_lzo.txt` | 2（未达成） | 85 | 0 / 0 | `warning: can't copy file time: Function not implemented` / `warning: can't copy file mode: Function not implemented`；`t_lzo.txt.lzo` 已写出 70 B |
| `lzop -dc /mnt/ram/t_lzo.txt.lzo` | 0 | 68 | 0 / 0 | `lzo-ok` |
| `brotli --version` | 0 | 72 | 0 / 0 | `brotli 1.2.1` |
| `brotli -o /mnt/ram/t_br.br /mnt/ram/t_br.txt` | 0 | 92 | 0 / 0 | `setting access bits failed for [/mnt/ram/t_br.br]: Function not implemented`（告警但 exit 0；`t_br.br` 11 B） |
| `brotli -dc /mnt/ram/t_br.br` | 0 | 87 | 0 / 0 | `br-ok` |
| `dialog --version` | 0 | 72 | 0 / 0 | `Version: 1.3-20260721` |

- **反假绿（15 条，去 `LD_LIBRARY_PATH`）**：全部 `exit code 127`、`handled=3 enosys=0 efault=0 other=10 mprotect=0`；首缺库：time/xxd/rev/look/dos2unix/unix2dos/figlet/bison `libc.so.6`、hexdump `libtinfo.so.6`、column `libsmartcols.so.1`、pv/flex `libm.so.6`、lzop `liblzo2.so.2`、brotli `libbrotlienc.so.1`、dialog `libdialog.so.15`。
- **结果汇总**：正向 26 条中 19 条符合、7 条未达成（dos2unix、unix2dos、flex `-o`、bison `-o`、lzop `-k`，及两条连带 `xxd` 读 `lf.txt`/`dos.txt` 不存在）；15 个程序中 10 个全过（time/xxd/hexdump/column/rev/look/pv/figlet/brotli/dialog）、5 个部分或未达成（dos2unix 0/1、unix2dos 0/1、flex 1/2、bison 1/2、lzop 2/3）。A/B 全部 `exec` 命令 `enosys=0 efault=0`、正向 `handled ≥ 10`。
- **缺口根因（按偏离登记，不改 §2 判据数值）**：
  ① **dos2unix/unix2dos exit 38**：临时输出文件 chmod 失败（`fchmodat`/`utimensat` 类调用回 `-ENOSYS`，littlefs 无 chmod/utimes，同 T129/T130 已登记边界），程序判失败中止、目标文件未生成，连带两条后续 `xxd` exit 2；
  ② **flex `-o` exit 1**：`fork failed`，负返回 `clone(220) ret -11`（EAGAIN，`ARKRTOS_PAGING_APPS_MAX=2` 下 fork 超上限），非新 syscall 缺口；
  ③ **bison `-o` exit 1**：`m4 subprocess failed: Invalid argument`，负返回 `clone3(435) ret -22`、`clone(220) ret -22 arg 00004111`（CLONE_VFORK|CLONE_VM，glibc posix_spawn 路径）——内核 `clone` 不支持 vfork 型 flags，m4 子进程起不来（新登记缺口）；
  ④ **lzop `-k` exit 2**：`utimensat`/`chmod` 类调用回 `-ENOSYS` 只产生 `can't copy file time/mode` 两条告警，但 lzop 以此退出码 2 结束；压缩数据已写出（`t_lzo.txt.lzo` 70 B）且 `lzop -dc` 正常解压；
  ⑤ **brotli `-o` 告警**：同 littlefs 权限位无关，`setting access bits failed` 只是告警，exit 0、`t_br.br` 11 B 写出、`-dc` 正常。

### 4.5 Boot B 读数（系统/网络/进程，18 条正向 + 18 条反假绿 + 7 条非判据观测）

| 命令（`LD_LIBRARY_PATH=/mnt/ram`，前缀省略） | 退出码 | handled | enosys / efault | 输出核对 |
|---|---|---|---|---|
| `free --version` | 0 | 64 | 0 / 0 | `free from procps-ng 4.0.8` |
| `ps --version` | 47（未达成） | 83 | 0 / 0 | `Error, do this: mount -t proc proc /proc` |
| `uptime --version` | 0 | 64 | 0 / 0 | `uptime from procps-ng 4.0.8` |
| `vmstat --version` | 0 | 64 | 0 / 0 | `vmstat from procps-ng 4.0.8` |
| `pgrep --version` | 0 | 65 | 0 / 0 | `pgrep from procps-ng 4.0.8` |
| `watch --version` | 0 | 52 | 0 / 0 | `watch from procps-ng 4.0.8` |
| `sysctl --version` | 0 | 29 | 0 / 0 | `sysctl from procps-ng 4.0.8` |
| `kill -l` | 0 | 27 | 0 / 0 | `HUP INT QUIT ... TERM ... KILL USR1 ...`（含 `TERM` 与 `KILL`） |
| `netstat -V` | 0 | 52 | 0 / 0 | `net-tools 2.10`（含 AF/HW 支持面） |
| `ifconfig --version` | 0 | 27 | 0 / 0 | `net-tools 2.10` |
| `route -V` | 0 | 27 | 0 / 0 | `net-tools 2.10` |
| `arp -V` | 0 | 27 | 0 / 0 | `net-tools 2.10` |
| `hostname --version` | 0 | 27 | 0 / 0 | `hostname 3.25` |
| `hostname` | 0 | 28 | 0 / 0 | `arkrtos` |
| `hdparm -V` | 0 | 27 | 0 / 0 | `hdparm v9.65` |
| `ethtool --version` | 0 | 50 | 0 / 0 | `ethtool version 7.2` |
| `traceroute -V` | 0 | 36 | 0 / 0 | `Modern traceroute for Linux, version 2.1.6` |
| `mtr --version` | 0 | 84 | 0 / 0 | `mtr 0.96` |

- **反假绿（18 条，去 `LD_LIBRARY_PATH`，`mtr-packet` 只此一条）**：全部 `exit code 127`、`handled=3 enosys=0 efault=0 other=10 mprotect=0`；首缺库：free/ps/uptime/vmstat/pgrep `libproc2.so.1`、kill/sysctl/ifconfig/route/arp/hostname/hdparm/mtr-packet `libc.so.6`、watch `libncursesw.so.6`、netstat `libselinux.so.1`、ethtool/traceroute `libm.so.6`、mtr `libjansson.so.4`。
- **非判据观测（读 `/proc` 实跑，7 条）**：`free` exit 0（handled=79，输出内存表 `Mem: 768 ...`）；`ps` exit 47（handled=83，同 `--version` 报错）；`uptime` exit 0（handled=71，`00:09:44 up 9 min, 0 users, load average: 0.00, 0.00, 0.00`）；`vmstat` exit 1（handled=66，`vmstat: Unable to create vmstat structure`）；`pgrep init` exit 1（handled=70，无输出）；`netstat -r` exit 1（handled=56，`/proc/net/route: No such file or directory` + `INET (IPv4) not configured in this system.`）；`ifconfig -a` exit 1（handled=33，`Warning: cannot open /proc/net/dev (No such file or directory). Limited output.` + `SIOCGIFCONF: Inappropriate ioctl for device`）。VFS 根无 `/proc`（§1.1），本批不改 VFS。
- **结果汇总**：正向 18 条中 17 条符合、1 条未达成（`ps --version` exit 47：libproc2 初始化读 `/proc` 失败，VFS 根无 `/proc`）；18 个程序中 17 个全过（`mtr-packet` 仅反假绿）、`ps` 未达成。

### 4.6 局部检查读数

- `tools/warn_gate.py`：`WARN-GATE OK`（322 个宿主可编 TU、零告警；含改动 5 个实现/测试 TU）。
- 宿主测试（gcc）：`linuxabi` 92.44%、`linuxabifork` 94.65%、`linuxabifutex` 95.08%，三档 `measure` 均 OK（0 failed）；受影响档并集 `arkrtos_elf` 97.93%（基线 97.91，`elf`/`elfup0` 97.75%，`elfoff` 为空档）、`shellmod` 100.00%（基线 100.0）、`shellauth` 98.70%（基线 98.7）。
- `tools/stack_guard_gate.py`：PASS（默认档=0 / LA64 开档有检查 / 关档零符号 / RV32 端口开档编得过 / 守卫与摘除未拆 / Kconfig 与两块板级接线在 / 示例有踩栈底任务 / 控制台栈钩子与放大在 / ② idle 上下文布防在读）。**环境适配如实登记**：本机 UCRT riscv 工具链启动即 `0xC0000135`，RV32 档改经临时 zig cc（clang）包装器编过——只换编译器驱动、未改门禁脚本与判据。
- `tools/kconfig/genboard.py --board qemu_loongarch64 --check`：`is up to date`。
- 栈探针（同镜像 8 KB 默认档，临时）：任务 14 栈 fill 峰值 5468 B（8192 的 66%），3 次连续 `exec` 成功、无 `[STK]`（修复前 6636 B、偶发 8076 B）。
- `ci_gate.check_encoding_eol()`：`ok encoding all own sources decode as utf-8 (1 vendored file(s) still GBK)`、`ok mixed-eol no file mixes CRLF and LF`；`ci_gate.check_doc_index()`：`ok doc-index all 238 docs pages are indexed (zh + en), and every en link resolves`。
- 未跑全量 `ci_gate` / `coverage_gate.py` 全模块（须用户明确许可）；未改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、未改档位集合。

### 4.7 未达成项与边界

- Boot A：dos2unix/unix2dos exit 38 与两条连带 `xxd` exit 2（littlefs `fchmodat`/`utimensat` -ENOSYS）、flex `-o` exit 1（fork EAGAIN，`ARKRTOS_PAGING_APPS_MAX=2`）、bison `-o` exit 1（`clone3`/`clone(0x4111)` -22，m4 子进程起不来）、lzop `-k` exit 2（-ENOSYS 告警致退出码 2，压缩/解压数据正常）未达成；其余 19 条正向符合、15 条反假绿全 127。
- Boot B：`ps --version` exit 47（无 `/proc`）未达成；其余 17 条正向符合、18 条反假绿全 127。
- 边界沿用 §1.2：只 QEMU LA64 动态档 L2 证据，不声称真机、不声称 100%；`dialog`/`watch` 只验 `--version`；`procps`/`net-tools` 实跑读 `/proc` 只作非判据观测项；`mtr-packet` 仅反假绿；`flex`/`bison` 只验生成一个 C 文件（均未达成）；`lzop`/`brotli` 只验单文件压缩/解压；`dos2unix`/`unix2dos` 只验 `-n` 转换一次（未达成）。
- 上传计数如实登记：Boot A 41 对、Boot B 37 对 `PUT-BEGIN`/`PUT-END`，串口只保留最后一次 `fs put: ok`（`fs put: ok` 计数无法与上传数逐条核对）；`[STK]` 只出现在 `kill -l` 的 `STKFLT` 信号名中，不是栈告警。
- 未提交临时探针/签名副本/夹具/日志。
