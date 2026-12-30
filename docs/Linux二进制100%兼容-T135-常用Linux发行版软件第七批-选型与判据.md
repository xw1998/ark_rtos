# T135：常用 Linux 发行版软件第七批（选型与判据，起批前冻结）

日期：2026-12-30　　起批前冻结，读数出来不改本文判据数值。

## 0. 一句话

用户指令「我们尽量多测一些常用的 linux 发行版软件，覆盖常用软件」。沿用 T119–T134 的 QEMU LA64 动态档
实跑流程，从 Debian sid（loong64）官方包再选 **70 个未与前批重复的常用发行版软件**（psmisc 5 个、
ncdu、lsusb、gettext-base 3 个、debianutils 3 个、util-linux 26 个、strace、sysstat 3 个、
binutils 13 个、iproute2 2 个、iputils-ping、lsof、rsync、screen、ccache、pciutils 2 个、
新增 48 个 soname 依赖库），不新增板级改动（沿用 T134 的 16 MiB littlefs 卷 + 24 MiB RAM + 32 MiB 帧池），
用原件签名副本分 7 个 boot 上传实跑，要求每个应用在 ArkRTOS 上真实可用（版本命令 exit 0 且输出符合判据，
确定性功能命令 exit 0 且输出/文件符合判据；反假绿不静默成功）。

## 1. 选型（缺口事实与根因）

### 1.1 逐条事实（只读复核，2026-12-30）

- **索引与来源**：Debian sid `loong64` 官方仓库索引，经清华镜像 `mirrors.tuna.tsinghua.edu.cn/debian/` 拉取
  （本机直连 `deb.debian.org` 约 9 KB/s 且被 reset）：`Packages.xz` 10 630 464 B（sha256
  `229cbed54333ed2dcb5997a9c7ab9866ea183e23a2ae54cf84b0dab77d72ac94`，`Last-Modified:
  Wed, 30 Dec 2026 02:00:35 GMT`），解压 `Packages` 63 140 502 B，74 062 个 `Package:` stanza。
  按包名解析 `Pre-Depends`/`Depends` 闭包后下载 `.deb` 原件（127 个 deb，43 MB），不改一个字节；
  样本签名副本走 `tools/sign_payload.py sign`（尾部 +32 B），原件保留。所有程序与库均需
  `ld-linux-loongarch-lp64d.so.1` + `libc.so.6`（下同）。
- **本批样本（70 个应用，全部 Debian 官方 loong64 包；binutils 13 个程序上传时去掉 `loongarch64-linux-gnu-`
  前缀改名，如 `loongarch64-linux-gnu-readelf` → `/mnt/ram/readelf`）**：

| 文件 | 包与版本 | 原件大小（B） | 签名副本（B） | 原件 sha256 |
|---|---|---|---|---|
| `addr2line` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 68600 | 68632 | `41948ed0c2c5ee5412c0b1d2c49f7cf70bd54452687ac65a7a364d1ba77d7d34` |
| `ar` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 68624 | 68656 | `734853823d096c837e94951cca0fe9540ab29fb33ce96e8cde82ce27e0fde674` |
| `as` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 462864 | 462896 | `e5fcebd85bbb13f98ca41abb44ea2f4b33531630a56ab8c930601379f2d14f0e` |
| `blkid` | `util-linux` 2.42.4-1 | 198704 | 198736 | `956d684da713ccd1232f95b8d9a45068f991830abd91d30dd9207055fe017367` |
| `c++filt` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 67984 | 68016 | `691b8e31a93e2146133d35906f8378a60af289fd590ffcd2ab2195b22f035a3c` |
| `ccache` | `ccache` 4.14.4-1 | 1706480 | 1706512 | `583cd6b1cf42c7f7bf6d461626d6935e7a3b5e1de887f0107321439447955a59` |
| `choom` | `util-linux` 2.42.4-1 | 133136 | 133168 | `4f572378faa32574ee86c9af0bfae6d9cc125416254c124924b547fe7f0c02c2` |
| `chrt` | `util-linux` 2.42.4-1 | 133136 | 133168 | `1aa9c90a0c1a024148699f862bf6aeb4f0d978e41a0d645017b86fc7e3b6d3ce` |
| `dmesg` | `util-linux` 2.42.4-1 | 135520 | 135552 | `3596bafa30a9912e8bdce9071b6e08f5773b8df0b0c207805f14e7469f2f231f` |
| `envsubst` | `gettext-base` 1.0-5 | 67688 | 67720 | `bfa4af362d753f931915f7a680038f43e0362931d9ea89d7cb911d0303ad52a6` |
| `fallocate` | `util-linux` 2.42.4-1 | 67600 | 67632 | `31f6c2c4b061922fe603acb5d60911c37e9e6837bc10e83033ece751c09342ba` |
| `findfs` | `util-linux` 2.42.4-1 | 67520 | 67552 | `b9b27a3181451dbf452ced38df3078eb596af356cb69b5b259f4d523aeb36cb4` |
| `findmnt` | `util-linux` 2.42.4-1 | 134672 | 134704 | `1865d1edf391e320ed21c2bc3dfd79d08a8d6bce462eedb01e6a843601213f80` |
| `flock` | `util-linux` 2.42.4-1 | 67664 | 67696 | `00c775dbf3718b2cf1319ca939ecf7f19cf22679327c47575ef47e4fdba2c1f1` |
| `fstrim` | `util-linux` 2.42.4-1 | 133136 | 133168 | `b1cc8232be00f986fb293cb979934ec5dd309bb6f3643ab7e722e0599aa60ce4` |
| `fuser` | `psmisc` 23.7-2+b1 | 69144 | 69176 | `5a8504828db03226b86cd0f31e1670be687a9d5b32a1f1d2e7f82318ed93095c` |
| `getopt` | `util-linux` 2.42.4-1 | 67600 | 67632 | `c367feb5f2092a2d5169dc55dbcfa8901e8af786e26ce46db94a478764a3020c` |
| `gettext` | `gettext-base` 1.0-5 | 67688 | 67720 | `aecc5748eea25ee79ab3c04436935c19a09ad68490ff4944e3740d80a87c1bf0` |
| `hardlink` | `util-linux` 2.42.4-1 | 133216 | 133248 | `0b72deba5d177acc8494c92289ba4e43b843a693a8384580a3b607796006296e` |
| `ionice` | `util-linux` 2.42.4-1 | 67600 | 67632 | `73092405e586b56400108c8572521bcecd8c7554469faeb30b3532e74827b4ff` |
| `iostat` | `sysstat` 12.7.5-2+b1 | 67776 | 67808 | `c0c7e32f5efd530eb6a0030ed04be7310863655c7f84af3d5313c1500210ea88` |
| `ip` | `iproute2` 7.3.0-1 | 814384 | 814416 | `e40a8823ff84c40bfb82d4b9473e59b4f460085c66e95fd49803624e044fc5dd` |
| `ipcmk` | `util-linux` 2.42.4-1 | 67664 | 67696 | `05b5316488c34420ffba1e1417f67279dc590b60cc6a63a4432d7ba4ac9ba346` |
| `ipcrm` | `util-linux` 2.42.4-1 | 133136 | 133168 | `735935ecb8c7d67d180d1df6eb15a348e8195fa9cebc32441596074538e68670` |
| `ipcs` | `util-linux` 2.42.4-1 | 133136 | 133168 | `f5bad90f7c989bea0323304c3712ff79f61c2b15cfdae21be0f90377359ef5d9` |
| `ischroot` | `debianutils` 5.25 | 67592 | 67624 | `9b3df8449b08454231c3fcb2c9764393210cde543673ac1fa165bfe7316032aa` |
| `killall` | `psmisc` 23.7-2+b1 | 69344 | 69376 | `e180597a4212a224eed4b219c6b90b54c22eb67566eb9d112ebf7e92f29167be` |
| `ld` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 1122352 | 1122384 | `d8d7abf6dbf2733a2b923ebc5a437949dc0a24c339fa54f4212340c7c24578b1` |
| `linux64` | `util-linux` 2.42.4-1 | 133304 | 133336 | `4adb14704c537f70a10b32a14f74a9d28a8601f4e5b374f8ed7a2cd188074292` |
| `logger` | `util-linux` 2.42.4-1 | 68176 | 68208 | `8c66e58c5fa76611e04b37ca5a2e26216ad981056871f02920bfb4458936a85b` |
| `lsblk` | `util-linux` 2.42.4-1 | 329744 | 329776 | `57d9ea56130aab0a03bf6f16f28f4bf2534d49f7db57e027923871b51efdef63` |
| `lscpu` | `util-linux` 2.42.4-1 | 198672 | 198704 | `6a570f31663674e4d2dc68cd687609ad1c567935631b829b9b9909a10c6e4fa1` |
| `lsipc` | `util-linux` 2.42.4-1 | 198672 | 198704 | `72b059713f956380557eb8cf3b04a1355ff3337f2590f4c283d2f0aa0708be60` |
| `lslocks` | `util-linux` 2.42.4-1 | 133552 | 133584 | `3212fbdc1d6d1b6473ac535e1eac3cea721f3aad9814198209c83ff9b807d38e` |
| `lsof` | `lsof` 4.99.7+dfsg-1 | 265960 | 265992 | `95307f3010576a89c6e84a029b426566e9c92407d9df755988294a14a539d8d8` |
| `lspci` | `pciutils` 1:3.15.0-2 | 134928 | 134960 | `95587a37b83737318f5d62bf0e72fb860eefc23fca2f53f4b1964e18fc24a12b` |
| `lsusb` | `usbutils` 1:019-1+b1 | 264312 | 264344 | `84b38e8293b3e858851e984582e7b7198aa038428e0bd6c4a06bf8535884cbad` |
| `mcookie` | `util-linux` 2.42.4-1 | 67664 | 67696 | `f30aba70cdeeb9d5b7cdc9f9cf919044726c6bee0ec0dab55302175ea4717fb6` |
| `more` | `util-linux` 2.42.4-1 | 133136 | 133168 | `3b913ae98e12b3b1c11b1c29cc8a2f7d7d86187c7db193cbe01d7d49da88d1e9` |
| `mountpoint` | `util-linux` 2.42.4-1 | 67520 | 67552 | `ec54a97ee4a4e403c05654333a1776bd2f97113559c4bb3134fb8ada87a5baaf` |
| `mpstat` | `sysstat` 12.7.5-2+b1 | 67784 | 67816 | `1788d990fa394a6a89e2661d7480084b61e1e782264e2e1458e7611af0fffcf2` |
| `namei` | `util-linux` 2.42.4-1 | 67600 | 67632 | `ca746a073eb67c6863eb17f4e9cb8deb5b99d6f8dc4f391ac90491d8ce7912b9` |
| `ncdu` | `ncdu` 1.22-1+b1 | 133112 | 133144 | `3db63027c5012535c0cecc20be9aadaae66dfc45ce47798b8ce38a3ad68636e7` |
| `ngettext` | `gettext-base` 1.0-5 | 67688 | 67720 | `e2215906a7cca2ec6ba68ee17545342eca0fe838140739fdabecaf558e12a8a4` |
| `nm` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 69472 | 69504 | `e8cb154309f9676ee08bec699f60bd43ed2fb9f59157fda0bbdc28a422bf5174` |
| `objcopy` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 203392 | 203424 | `41665da891a0c317d88d5eff82b40529776c42177d06bf5f28f75756445961b8` |
| `objdump` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 470080 | 470112 | `a40bd9185236f34924924deb4d6d7289255d38dc5185032c197eeee667545d66` |
| `peekfd` | `psmisc` 23.7-2+b1 | 68128 | 68160 | `b06a11a78c38c671a33815d75d7ef0bcfae2d6ef214a3333d925f493b68ff9de` |
| `pidstat` | `sysstat` 12.7.5-2+b1 | 67784 | 67816 | `07781b91c299db862c78806a813e38f2e6de63c20793b0e6c2a6ebf84f117af2` |
| `ping` | `iputils-ping` 3:20250605-1+b1 | 213272 | 213304 | `1f35c26c9d830abcfe47384012002377e5561c65dc25be169dbb63bdfabacec1` |
| `prlimit` | `util-linux` 2.42.4-1 | 133648 | 133680 | `ed8be8c874f88fc76e029d85594dff95c65722ee8dcfd66b45958f8ce5f4260d` |
| `prtstat` | `psmisc` 23.7-2+b1 | 68056 | 68088 | `b76e096dc800d8cba9f75f4175b0bd7702394599613d3357511a37e425f881bd` |
| `pstree` | `psmisc` 23.7-2+b1 | 69120 | 69152 | `3d648273d9a72af3fb929725cd9d234017882f9470683b7eaf97044c0c1fb449` |
| `ranlib` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 68408 | 68440 | `1d677cb90a95c8b9e271eb9fdc1002966848d341844ff70e27cd9203ca1d2a65` |
| `readelf` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 929656 | 929688 | `889ca69b11a2ae538900bee6e8489cf70f9f1b1b7dda908827afb244f723d964` |
| `rsync` | `rsync` 3.5.2+ds1-2+b1 | 738256 | 738288 | `6b75360e131b1dfb1dcb2f0f5bc022d528ab27c4ab3bff4e0925a3c8167af4b3` |
| `run-parts` | `debianutils` 5.25 | 68016 | 68048 | `f736cec14e7a573c1fe49d588084ab70852e0f5039da23d7c0690bb704833470` |
| `screen` | `screen` 5.0.2-1 | 543112 | 543144 | `7b783c493fbb4ce660f6ad23c48227e7474814e0d8293ecdbacbbf29acbdca05` |
| `setarch` | `util-linux` 2.42.4-1 | 133304 | 133336 | `4adb14704c537f70a10b32a14f74a9d28a8601f4e5b374f8ed7a2cd188074292` |
| `setpci` | `pciutils` 1:3.15.0-2 | 67760 | 67792 | `78badcc0143b40be844cde9b06464d6b6fcd948ada78ba788724bcc7968c2c04` |
| `setpriv` | `util-linux` 2.42.4-1 | 133136 | 133168 | `ae2605bb6f9ca2d5f297f9dbae41a1535bc855e132e1a296c8c7c4e9ee47a0e9` |
| `setsid` | `util-linux` 2.42.4-1 | 67520 | 67552 | `b1ab4035c60b54dcde21fb0e9f4d6d7c542a3bd25c682726a7d84d466fbf4243` |
| `size` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 68312 | 68344 | `916095aa61d065b5f73dd09f4eb90265c44a47977f2a9d2fdb0f0bc725d841db` |
| `ss` | `iproute2` 7.3.0-1 | 281160 | 281192 | `d40f0a99861481d7c3ba48e789c9dd0db619d2da7be62b4184d03d7c66d9fe74` |
| `strace` | `strace` 7.3+ds-1 | 1706296 | 1706328 | `7607efa85fb896ec86fa9f8c2ce5730191882f4e1e9f7a292a26446f651e2d16` |
| `strings` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 68448 | 68480 | `43dc9b4308dcc4d36c1f0bf4809d08a01f40c6a08f1f428e0d966d4ccd36e8bc` |
| `strip` | `binutils-loongarch64-linux-gnu` 2.47.50.20261212-1 | 135456 | 135488 | `3b43d53098110cbbe85eb6cf4c169fa916ab8a2287303ac1e8d636fafbb6bc76` |
| `taskset` | `util-linux` 2.42.4-1 | 133136 | 133168 | `48768ca181848acac0316caea4c51c92a4d4a68faa398a43d638d4c7b46a1eb3` |
| `tempfile` | `debianutils` 5.25 | 67688 | 67720 | `bd40cf7765dba0d047ef2236f77030b53233fe45778aa7dc697b37cc9d2269fd` |
| `whereis` | `util-linux` 2.42.4-1 | 67600 | 67632 | `d3c0132ee1e41ed1815f0c32fe9a210fbc0be9ead2ed12560557712f6db604e1` |

- **本批新增依赖库（48 个 soname，Debian 官方 loong64 包；基线 `ld`/`libc`/`libm`/`libresolv` 沿用 T131/T134
  的 glibc 2.43-9，见下）**：

| soname | 包与版本 | 原件大小（B） | 签名副本（B） | 原件 sha256 |
|---|---|---|---|---|
| `libacl.so.1` | `libacl1` 2.4.0-2 | 67296 | 67328 | `7e611edd0838ea927f817c74bc732f3eed8a1341b6f391d51620640b76403af7` |
| `libaudit.so.1` | `libaudit1` 1:4.2.2-1 | 264000 | 264032 | `a29751f1ffb3bdc843c80a3d83f6a0f70ec66e005c2f832ac3fe6b047c052cbd` |
| `libbfd-2.47.50-system.20261212.so` | `libbinutils` 2.47.50.20261212-1 | 1523520 | 1523552 | `861b35fd09e6b7f136c276127c461b96f06595b9bd7c9e14a8df53ae3510dd99` |
| `libblake3.so.0` | `libblake3-0` 1.8.2-4 | 67480 | 67512 | `d4ac0aa7fcf33c2e690681e9a26df6f010127a8fc81bbee1cc0052fa44a04b78` |
| `libblkid.so.1` | `libblkid1` 2.42.4-1 | 461680 | 461712 | `25f849d27bda798a4515e85e98ddfc3f15dc52b756cbb509d818900e8e3260b7` |
| `libbpf.so.1` | `libbpf1` 1:1.8.0-1 | 526440 | 526472 | `3c77a6fa8fdb152cb8fc5f66544143f860e8092567e7a272b7bfbef6b6a39243` |
| `libcap-ng.so.0` | `libcap-ng0` 1.0-3 | 67352 | 67384 | `d7a8d98bf0cf5e6d61534615a6814befcedc58542a718a3526a33ebfb281fa99` |
| `libcap.so.2` | `libcap2` 1:2.78-1+b3 | 67640 | 67672 | `60138cb3763b9d8ebbbfc6d6c4da3c129e797e3e6f0e074775c9510fa90b4301` |
| `libcom_err.so.2` | `libcom-err2` 1.47.4-1+b4 | 67360 | 67392 | `d6c5dfdc9839925bd6920e19c2f701f9b0a55aff3e9dbd3b06b2c64a4ef02297` |
| `libcrypto.so.3` | `libssl3t64` 3.6.5-2 | 5646216 | 5646248 | `80562e5bf2e4a42c01f60c1afefd512f9622199f59fe485cbfd49ea374ed8d19` |
| `libcrypto.so.4` | `libssl4` 4.0.4-2 | 5511208 | 5511240 | `324b9743d18d93ec2360b919f16a8c430e75f1d08950aa2eda2b4cd26ce944c4` |
| `libctf-nobfd.so.0` | `libctf-nobfd0` 2.47.50.20261212-1 | 265144 | 265176 | `b47f92b07c206d355133f5a1cfcffdfe47ffd30ffba124e3bf9812b61de54ba5` |
| `libctf.so.0` | `libctf0` 2.47.50.20261212-1 | 265360 | 265392 | `a3c25ec2f150f1c6411350d5bf3b01b5b0774587236dcfdf63ae2b7446399c3e` |
| `libelf.so.1` | `libelf1t64` 0.197-2 | 199080 | 199112 | `89353b1c5871eadbad8c3584ec4e6f4a18ab03f26ddb685eb92b2c756c5597cd` |
| `libfmt.so.12` | `libfmt12` 12.2.1+ds1-1 | 199336 | 199368 | `54f81ccd07cd3594936b1bdd8c5e51f4fb2f41fb080fded264fc333b90d9a282` |
| `libgcc_s.so.1` | `libgcc-s1` 17-20261212-2 | 395592 | 395624 | `9a4623e80bcc91e7b8331991236243117faf535c4d7b25f625b9d599edc36b0a` |
| `libgssapi_krb5.so.2` | `libgssapi-krb5-2` 1.22.3-1+b1 | 400384 | 400416 | `77c9852023d9917e245e8bc73d1b73163d4ae5aa135516ef7ed427946d970cb5` |
| `libhiredis.so.1.1.0` | `libhiredis1.1.0` 1.2.0-6+b4 | 133056 | 133088 | `a04a9df4c3e3e2423b08960fc2e04ebf09ba5e6be20e59b53ce74e7eebacef66` |
| `libidn2.so.0` | `libidn2-0` 2.3.8-5 | 264128 | 264160 | `ce01214884595b5fb4ee3041918966f30b03331e7f4362b2ec68e14943f42647` |
| `libjansson.so.4` | `libjansson4` 2.15.1-1 | 133064 | 133096 | `180c365cfdadf53b15a2f29f6dec36278e3b504c6a349580e44d651dd40be2ab` |
| `libk5crypto.so.3` | `libk5crypto3` 1.22.3-1+b1 | 199256 | 199288 | `b75418d1eca07d4936428d6698e614aa2d53d298d99695180075359b8fecba74` |
| `libkeyutils.so.1` | `libkeyutils1` 1.6.3-6+b2 | 67296 | 67328 | `90a283662579763bdf23c3b25f5ddc346bc05371426ab3e367128af10bf980cd` |
| `libkmod.so.2` | `libkmod2` 34.4-1 | 132984 | 133016 | `25588bafbb969b935417323b0c977484e26b78bed9147d29179bd8896e0689ee` |
| `libkrb5.so.3` | `libkrb5-3` 1.22.3-1+b1 | 994176 | 994208 | `142f0ad0a578f5a6b057b7fbdd4ebb94b9c6eee11fe807b49738663a9c97918c` |
| `libkrb5support.so.0` | `libkrb5support0` 1.22.3-1+b1 | 68480 | 68512 | `c141cf78df7e9573fad65c1a2498635016754151da301727d3ba938280b42fe3` |
| `liblz4.so.1` | `liblz4-1` 1.11.1-2 | 199104 | 199136 | `f2513e386e28b60033eaa2102f743d54d87e002824625d625b5db85bad372210` |
| `libmnl.so.0` | `libmnl0` 1.0.5-3+b2 | 67368 | 67400 | `4c9f8f68f93108a27f64eac6a10ee1e56eef299fa7b1932a85c5a1c68c391baf` |
| `libmount.so.1` | `libmount1` 2.42.4-1 | 592464 | 592496 | `07201d4e06870a172a6c76ce9c87f57dcf80338a9071fcf17149e097688af937` |
| `libncursesw.so.6` | `libncursesw6` 6.6+20260608-2 | 263976 | 264008 | `6cfc75c0dcdfb17c15a4e1acaec34b7e0b88a9c9a593e2e51fcfe5aeea807b30` |
| `libopcodes-2.47.50-system.20261212.so` | `libbinutils` 2.47.50.20261212-1 | 326544 | 326576 | `6137b943d1d83d6d198053a8b57fbdda2423964643acd71b9010666ef2ed0b74` |
| `libpam.so.0` | `libpam0g` 1.7.0-8 | 132984 | 133016 | `bf555428c75c5bd012e5a501bb94c0be11c7829bf07db82906485576660b8d68` |
| `libpci.so.3` | `libpci3` 1:3.15.0-2 | 133600 | 133632 | `8fc862ca4cb02a5b845a8892f9d4ee9b2972db46a43c49c9fb6ad6aacb14b443` |
| `libpcre2-8.so.0` | `libpcre2-8-0` 10.49-1 | 788960 | 788992 | `9ccedd73c1df5f8edead9782830ef1bd7b1c3557ede65fc0efe09f8694434b91` |
| `libpopt.so.0` | `libpopt0` 1.19+dfsg-3 | 67880 | 67912 | `e62df9e9dc91b1808b9a7f0b45aa68a861a7f9b0cbe563783eb381979a384178` |
| `libselinux.so.1` | `libselinux1` 3.12-1 | 264264 | 264296 | `898ca3f949353ae65232dda9c9f6df97d1fb0e996f60c31d4be23dc9f480fb77` |
| `libsframe.so.3` | `libsframe3` 2.47.50.20261212-1 | 67712 | 67744 | `4b12c1159c13e950e8d6da844afcee4005ec295f8e297c8163491632b153f988` |
| `libsmartcols.so.1` | `libsmartcols1` 2.42.4-1 | 395280 | 395312 | `8bb12bc1db7f1c219059e470ad2eb6b275b5eff0651607c3bbac2845ac13fc32` |
| `libstdc++.so.6` | `libstdc++6` 17-20261212-2 | 2895416 | 2895448 | `2b43f1bd9fd2a1ee84663337853e048681792c1a8165f7046a5fe3e6e7054cd2` |
| `libsystemd.so.0` | `libsystemd0` 263-1 | 1447384 | 1447416 | `3e80056fc7efdf42a040c2ff167918e39468df75b9917aa0a97cd36a4838d344` |
| `libtbb.so.12` | `libtbb12` 2023.1.0-3 | 338392 | 338424 | `ff59443b0d76c60972951f93bfb3006b52779de3ca6f656ec8fdc6d8daeed7f4` |
| `libtinfo.so.6` | `libtinfo6` 6.6+20260608-2 | 265360 | 265392 | `5e048fa5b62ecc66624da856880f16d253887b86f63c16cbba63cecbdd2569bb` |
| `libtirpc.so.3` | `libtirpc3t64` 1.3.7+ds-1 | 264416 | 264448 | `da1c8f0f256ba51a16969f833b35e29b6bcc16c0e3cb14c3aa9b5def0b78f10d` |
| `libudev.so.1` | `libudev1` 263-1 | 330616 | 330648 | `48feaa5addc16005dedce1deb5b71face2151296f3c6d002d6b54608d5c62138` |
| `libunistring.so.5` | `libunistring5` 1.4.2-1 | 2033520 | 2033552 | `b0e11089bb08355216ffda0ef6e4c6b5dc2862978d2f0cdc35b560b311846a85` |
| `libusb-1.0.so.0` | `libusb-1.0-0` 2:1.0.30-1 | 133000 | 133032 | `8743ac1e3ec85e8d4285e8f34c94c5668a9afed20051f7aea54968febb2cb897` |
| `libxxhash.so.0` | `libxxhash0` 0.8.3-2+b2 | 67216 | 67248 | `c175ee046ee6cd8f6314833d601e0e714a25f1ba705776a7aee8e8e391bac842` |
| `libz.so.1` | `zlib1g` 1:1.3.dfsg+really1.3.2-4 | 133408 | 133440 | `1a623de7a0b86365fb5eef5b53945f643512b300c7afb8d680d9690f6e65e1b5` |
| `libzstd.so.1` | `libzstd1` 1.6.0+dfsg-1 | 919504 | 919536 | `dc2d721cde49fcc6e33f5d2b921d1f5a3483b36c7a281e3278d44673d21e7c87` |

- **libc 口径**：沿用 T131/T134 的 glibc 2.43-9 四件（不升 sid 的 2.44-7）。符号版本读原件证实本批全部
  样本（应用 + 新增库）的最大需求为 `GLIBC_2.42`（`screen` 2.42、`libtinfo.so.6` 2.42、`chrt` 2.41；
  其余 ≤`GLIBC_2.38`），2.43-9 足够：

| 文件 | 包与版本 | 原件大小（B） | 签名副本（B） | 原件 sha256 |
|---|---|---|---|---|
| `ld-linux-loongarch-lp64d.so.1` | `libc6` 2.43-9 | 201280 | 201312 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` |
| `libc.so.6` | `libc6` 2.43-9 | 1853352 | 1853384 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` |
| `libm.so.6` | `libc6` 2.43-9 | 788344 | 788376 | `62b896e0f0149d12cdb0513cb6aff93c204ad71f40d772da81f0786380742571` |
| `libresolv.so.2` | `libc6` 2.43-9 | 67600 | 67632 | `927f651713431aa6aff1f87ecd683e46e8b2b91081552ea0bc490a45b39658e3` |

- **DT_NEEDED 闭包（非 glibc 部分；每行 `应用 → 直接依赖`，闭包为传递闭包）**：

  - Boot A：`pstree` → `libtinfo.so.6`；`ncdu` → `libncursesw.so.6`、`libtinfo.so.6`；`lsusb` → `libusb-1.0.so.0`、`libudev.so.1`；`lscpu` → `libsmartcols.so.1`；`blkid` → `libblkid.so.1`；`dmesg` → `libtinfo.so.6`；`more` → `libtinfo.so.6`；`logger` → `libsystemd.so.0`；`mountpoint` → `libmount.so.1`。
  - Boot B：`lsblk` → `libblkid.so.1`、`libmount.so.1`、`libsmartcols.so.1`、`libtinfo.so.6`、`libudev.so.1`；`findmnt` → `libmount.so.1`、`libblkid.so.1`、`libsmartcols.so.1`、`libudev.so.1`；`lslocks` → `libmount.so.1`、`libsmartcols.so.1`；`prlimit` → `libsmartcols.so.1`；`namei` → `libselinux.so.1`。
  - Boot C：`readelf` → `libctf-nobfd.so.0`、`libz.so.1`、`libzstd.so.1`、`libsframe.so.3`；`objdump` → `libopcodes-2.47.50-system.20261212.so`、`libctf.so.0`、`libbfd-2.47.50-system.20261212.so`、`libsframe.so.3`；`nm` → `libbfd-2.47.50-system.20261212.so`；`ar` → `libbfd-2.47.50-system.20261212.so`；`strings` → `libbfd-2.47.50-system.20261212.so`；`strip` → `libbfd-2.47.50-system.20261212.so`；`objcopy` → `libbfd-2.47.50-system.20261212.so`；`size` → `libbfd-2.47.50-system.20261212.so`；`addr2line` → `libbfd-2.47.50-system.20261212.so`；`c++filt` → `libbfd-2.47.50-system.20261212.so`；`ranlib` → `libbfd-2.47.50-system.20261212.so`；`ld` → `libbfd-2.47.50-system.20261212.so`、`libctf.so.0`、`libjansson.so.4`；`as` → `libopcodes-2.47.50-system.20261212.so`、`libbfd-2.47.50-system.20261212.so`、`libz.so.1`、`libzstd.so.1`。
  - Boot D：`ip` → `libselinux.so.1`、`libbpf.so.1`、`libelf.so.1`、`libmnl.so.0`、`libcap.so.2`；`ss` → `libselinux.so.1`、`libtirpc.so.3`、`libbpf.so.1`、`libmnl.so.0`、`libcap.so.2`；`ping` → `libcap.so.2`、`libidn2.so.0`；`lsof` → `libtirpc.so.3`、`libselinux.so.1`。
  - Boot E：`rsync` → `libacl.so.1`、`libpopt.so.0`、`libidn2.so.0`、`liblz4.so.1`、`libzstd.so.1`、`libxxhash.so.0`、`libcrypto.so.4`、`libz.so.1`；`screen` → `libtinfo.so.6`、`libpam.so.0`。
  - Boot F：`ccache` → `libblake3.so.0`、`libfmt.so.12`、`libxxhash.so.0`、`libzstd.so.1`、`libhiredis.so.1.1.0`、`libstdc++.so.6`、`libm.so.6`、`libgcc_s.so.1`；`setpriv` → `libcap-ng.so.0`。
  - Boot G：`lspci` → `libpci.so.3`、`libkmod.so.2`；`setpci` → `libpci.so.3`；`fstrim` → `libmount.so.1`；`lsipc` → `libsmartcols.so.1`；`findfs` → `libblkid.so.1`。
  - 其余未列出的应用（如 psmisc 的 killall/fuser/peekfd/prtstat、gettext-base、debianutils、util-linux 多数子命令、
    sysstat、lsof 以外）直接依赖只有 `libc.so.6` + `ld-linux-loongarch-lp64d.so.1`（或其库已在同 boot 闭包内）。
- **资源与上传口径（沿用 T132–T134）**：T134 板级永久几何（16 MiB 卷 `ARKRTOS_QEMU_BLK_SIZE = 16 777 216 B`、
  RAM 24 MiB `__ram_end = 0x01c00000`、帧池 8192 帧）本批不改。`fs put <path> <len>` + 256 B/chunk（ACK 0x06 /
  NAK 0x15）约 5.5 KB/s；7 个 boot 各自独立 QEMU 实例（TCP chardev 串口）并行上传/运行。每个 boot 先
  `rm /mnt/ram/cap.bin`（释放 655 360 B，T131 先例）并 `mkdir /mnt/ram/lib64`；卷上仅余预置 `hello.txt`（17 B）。
  单 boot 最大为 Boot G 14 759 624 B + 17 B，距 16 777 216 B 余 2 017 575 B（约 1.92 MiB）。
- **前批已测（T119–T134，本批不重复）**：coreutils/sed/gzip/mawk/diff/grep/ls/bash/tar/lua5.4/sqlite3/patch/dash/
  ed/m4/vim-tiny/time/xxd/hexdump/column/rev/look/pv/dos2unix/unix2dos/figlet/flex/bison/lzop/brotli/dialog/
  procps(free,ps,kill,uptime,vmstat,pgrep,watch,sysctl)/net-tools/hostname/hdparm/ethtool/traceroute/mtr/make/find/
  xargs/tree/bc/less/nano/jq/gawk/bzip2/zip/unzip/xz/zstd/nc.openbsd/dc/busybox/cpio/lz4/pigz/strace(-V)/perl/git/
  pkgconf/zsh/tclsh8.6/file/openssl/ssh/socat/python3.14/vim.basic/tmux/htop/wget。
- **不选与降级登记（按实测闭包体积/风险）**：
  - `curl`：闭包 22 931 160 B（27 文件，含 `libssl3`+`libssl4` 两套 `libcrypto`，因 `libldap2` 需 `libssl3`），
    超 16 MiB 卷，未选；
  - `dig`/`bind9-dnsutils`：闭包 23 101 096 B（31 文件，`libdns`+`libisc`+`libxml2`+`krb5`+`libcrypto.so.3` 等），
    超卷，未选；
  - `cmake`：`.deb` 15 711 132 B、装后约 60 MB，超卷，未选；
  - `strace`：T130 实测 ptrace 跟踪会导致 QEMU 内核停机，本批只测 `strace -V`（不跟踪进程）；
  - 已下载未选的其它闭包包（zip/unzip/tree/curl 相关/systemd 等）不入样；已下载种子中的 `bind9`、`libpam-modules`
    等不选。

### 1.2 选型结论与诚实边界

1. **不改板级、不改内核**：本批沿用 T134 收口后的 QEMU LA64 板级几何与动态档构建参数（见 §2.1），不新增
   Kconfig/defconfig 改动，MCU / 非 MMU 板默认资源不动。若实跑暴露 Linux ABI/syscall 缺口，按判据修复并在
   §1.3/§4 登记，读数出来不改 §2 判据数值。
2. **样本分组与容量预算（7 个 boot；每个 boot 都重传基线四库 2 910 704 B（签名副本），合计含签名副本、
   数据夹具与 Boot A 的 busybox）**：

| boot | 应用 | 依赖库（非基线） | 数据夹具 | 合计（B） | 体积（MiB） |
|---|---|---|---|---|---|
| A | `pstree`, `killall`, `fuser`, `peekfd`, `prtstat`, `ncdu`, `lsusb`, `envsubst`, `gettext`, `ngettext`, `tempfile`, `run-parts`, `ischroot`, `lscpu`, `blkid`, `dmesg`, `more`, `flock`, `getopt`, `logger`, `setsid`, `taskset`, `whereis`, `fallocate`, `mountpoint`, `ionice`, `strace`, `iostat`, `mpstat`, `pidstat` | `libsystemd.so.0`, `libpcre2-8.so.0`, `libmount.so.1`, `libblkid.so.1`, `libsmartcols.so.1`, `libudev.so.1`, `libtinfo.so.6`, `libselinux.so.1`, `libncursesw.so.6`, `libusb-1.0.so.0` | srcdir/t.txt（9 B）；busybox 签名副本（985 688 B） | 13238329 | 12.63 |
| B | `lsblk`, `findmnt`, `lslocks`, `prlimit`, `namei`, `chrt`, `choom`, `hardlink` | `libsystemd.so.0`, `libpcre2-8.so.0`, `libmount.so.1`, `libblkid.so.1`, `libsmartcols.so.1`, `libudev.so.1`, `libtinfo.so.6`, `libselinux.so.1` | — | 8655928 | 8.25 |
| C | `readelf`, `objdump`, `nm`, `ar`, `strings`, `strip`, `objcopy`, `size`, `addr2line`, `c++filt`, `ranlib`, `ld`, `as` | `libbfd-2.47.50-system.20261212.so`, `libzstd.so.1`, `libopcodes-2.47.50-system.20261212.so`, `libctf.so.0`, `libctf-nobfd.so.0`, `libz.so.1`, `libjansson.so.4`, `libsframe.so.3` | elfin（929 656 B）、libt.a（1 430 B）、t_sha.txt（10 B） | 11280376 | 10.76 |
| D | `ip`, `ss`, `ping`, `lsof` | `libunistring.so.5`, `libkrb5.so.3`, `libzstd.so.1`, `libpcre2-8.so.0`, `libbpf.so.1`, `libgssapi_krb5.so.2`, `libtirpc.so.3`, `libselinux.so.1`, `libidn2.so.0`, `libk5crypto.so.3`, `libelf.so.1`, `libz.so.1`, `libkrb5support.so.0`, `libcap.so.2`, `libmnl.so.0`, `libcom_err.so.2`, `libkeyutils.so.1` | — | 11811832 | 11.26 |
| E | `rsync`, `screen` | `libcrypto.so.4`, `libunistring.so.5`, `libzstd.so.1`, `libtinfo.so.6`, `libidn2.so.0`, `libaudit.so.1`, `liblz4.so.1`, `libz.so.1`, `libpam.so.0`, `libpopt.so.0`, `libcap-ng.so.0`, `libacl.so.1`, `libxxhash.so.0` | srcdir/t.txt（9 B） | 14185521 | 13.53 |
| F | `ccache`, `ipcs`, `ipcrm`, `ipcmk`, `linux64`, `mcookie`, `setarch`, `setpriv` | `libstdc++.so.6`, `libzstd.so.1`, `libgcc_s.so.1`, `libtbb.so.12`, `libfmt.so.12`, `libhiredis.so.1.1.0`, `libblake3.so.0`, `libcap-ng.so.0`, `libxxhash.so.0` | — | 10502416 | 10.02 |
| G | `lspci`, `setpci`, `fstrim`, `lsipc`, `findfs` | `libcrypto.so.3`, `libsystemd.so.0`, `libzstd.so.1`, `libpcre2-8.so.0`, `libmount.so.1`, `libblkid.so.1`, `libsmartcols.so.1`, `libudev.so.1`, `libselinux.so.1`, `libpci.so.3`, `libz.so.1`, `libkmod.so.2` | — | 14759624 | 14.08 |

   说明：Boot A 的 busybox 为 T130 已验收的签名副本（985 688 B，原件 985 656 B + 32 B，sha256
   `dbe6e2c24ffcef63dd42daac7cfabdd18a9c2aaea7620b20d7c43d025c6c818c`，仅用于 `envsubst` 管道夹具；
   `srcdir/t.txt` = `rsync-ok\n`（9 B）。
3. **数据夹具（不签名，直接上传到 `/mnt/ram/`）**：
   - `t_sha.txt` = `hello ark\n`（10 B；sha256 `ccfbba77ab7b04d9f3d176bbbe5963f019341c65fdbba077dd155dbbd511b07f`）；
   - `elfin` = binutils 包内 `loongarch64-linux-gnu-readelf` 原件（929 656 B，sha256
     `889ca69b11a2ae538900bee6e8489cf70f9f1b1b7dda908827afb244f723d964`），供 readelf 分析；
   - `libt.a` = 宿主用 LoongIDE 工具链编的 `t.o`（源码 `int tmain(void){return 42;}`）打包（1 430 B，sha256
     `41417b1749c26363f11b4782bf07c57e0f200f26753c0f00a4b9cd734973a7d9`），供 ar/nm/size；
   - `srcdir/t.txt` = `rsync-ok\n`（9 B，sha256 `803330cade3da370fa39e2d6364219b8bca518388b13c930d722d4cdef8fa2de`），
     供 rsync 本地复制与 ncdu 扫描。
4. **诚实边界（不做/测不到的，写清楚）**：
   - 证据只到 QEMU L2，不是真机；不声称 100% 兼容，只声称 §2.2 列出的命令与输出的实测结果；
   - 权限/设备类工具（`lscpu`/`blkid`/`lsusb`/`lsblk`/`findmnt`/`lslocks`/`lspci`/`setpci`/`fstrim`/`dmesg`/`ping`/
     `ip`/`ss`/`lsof`/`screen`/`ccache`/`iostat`/`mpstat`/`pidstat`/`ipcs`/`ipcrm`/`ipcmk`/`logger` 等）本批只测
     版本命令（及少数据定性的本地功能命令）；无真实设备树/PCI 枚举/网卡对端/PTY/SysV IPC 管理，不声称这些
     功能兼容；`screen` 无 PTY 不起交互会话；`lsusb`/`lspci` 无 USB/PCI 设备可列；`ping` 无外网；
   - `strace` 只测 `-V`（跟踪进程会触发 T130 已知停机，不做）；`binutils` 的 `ld`/`as`/`addr2line`/`ranlib`/
     `strip`/`objcopy`/`objdump` 只测 `--version`（`readelf`/`ar`/`nm`/`size`/`strings`/`c++filt` 另有确定性功能命令）；
   - `getopt` 功能命令受 shell `exec` 8 token 上限约束只测 `-o ab: -- -b v`（不含 `-a`）；`envsubst` 管道功能靠
     busybox `sh -c`；`ncdu` 只测 `-o` 非交互导出 JSON（不测交互界面）；`rsync` 只测本地目录复制（无远端）；
   - 不改发行版二进制内容（只追加 32 B 签名副本）；不改门禁脚本、覆盖率基线、档位集合；不改 App 窗口尺寸
     （沿用 T132 探针头的 512 MB 窗口）；全量 `ci_gate`/`coverage_gate.py` 须用户明确许可；
   - 不新建分支、逐文件 `git add`（禁 `git add -A`/`git add .`）、只推 `origin master`；临时脚本/日志/样本副本
     不入库、未获许可不删除。

### 1.3 勘误（实现与实测后登记；不改 §2 判据数值）

1. **原 §1.2-1「不改内核」勘误为有 3 处源码改动**（实跑暴露真 Linux ABI 缺口，按 §1.2-1 后半句修复并登记）：
   - `prctl(PR_SET_KEEPCAPS=8)` / `prctl(PR_GET_KEEPCAPS=7)` 未实现：`ping -V` 首轮报 `prctl: Invalid argument`（exit -1），
     iputils `limit_capabilities()` 调 `PR_SET_KEEPCAPS(1)` 后 `0`；已补每进程 `keepcaps` 旗标（0/1 合法，>1 -EINVAL，
     fork 继承、exec 清零），实现提交 `83c72b8`。修复后 `ping -V` exit 0 输出 `ping from iputils 20250605`。
   - `open/openat` 忽略 `O_DIRECTORY`：`rsync -r` 首轮 sender 打开叶节点报 `send_files failed to open
     "/mnt/ram/srcdir/t.txt": Is a directory (21)`（exit 23）；已对普通文件加 `O_DIRECTORY -> -ENOTDIR`
     （`83c72b8`）。
   - fork 子进程当前目录未继承父：`rsync -r` 第二轮（首错修掉后）报
     `rsync: [receiver] mkstemp "/mnt/ram/dst/srcdir/.t.txt.XXXXXX" failed: No such file or directory (2)`
     （exit 23，同时 `default_perms_for_dir: sys_acl_get_file(srcdir, ...): No such file or directory` 同一根因）：
     `lx_proc_fork_child()` 调 `lx_proc_zero()` 把子进程 cwd 复位成 `/` 且未复制父 cwd，rsync 3.5.2 receiver 是 fork
     出来的子进程，用相对名 `srcdir/.t.txt.XXXXXX` 解析到 `/srcdir`；已在 `lx_proc_fork_child()` 的 `pslot >= 0`
     分支加 `lx_copy_str(s_proc[slot].cwd, LX_PATH_MAX, s_proc[pslot].cwd)`（Linux `copy_fs` 同义），实现二（提交 `6109567`）。
2. **`peekfd -V` 冻结判据「exit 0」未达成，已定性为上游行为**：psmisc 23.7 上游 `src/peekfd.c` 的
   `case 'V': print_version(); return 1;`——打印版本后显式 `return 1`；实测输出 `peekfd (PSmisc) 23.7` 命中版本子串，
   仅退出码为 1。不改上游、不改命令，Boot A 按 35 条中 34 条 exit 0 报，其余 34 条 exit 0。
3. **`ccache --version` 冻结判据（无 HOME）exit 1，已定性为环境装配而非内核缺口**：输出
   `ccache: error: Could not determine home directory from $HOME or getpwuid(3)`——guest 未设 `HOME` 且无
   `/etc/passwd`；新增诊断用例 `F_ccache_home`（在冻结命令前加 `HOME=/mnt/ram`）exit 0 输出 `ccache version 4.14.4`，
   证明二进制本身可用。不改 §2 数值，Boot F 按 7/8 报（另附诊断 1 条 PASS）。
4. **Boot E 首轮 7 个 boot 并行时启动超时 PRE-FAIL**（`selftest marker not seen`，7 个 QEMU 并行致 Boot E 启动自检
   超过 240 s）：备份后单独重跑（`bootE_run.out`），耗时约 29 min/次；本批 Boot E 为单实例单独运行读数。
5. **启动自检既有噪声**：串口日志含 `[sec] FILTER FAIL`、`[dup] FAIL: 5 checks failed`、`[fork] FAIL: 29 checks
   failed`（单实例对照日志同样存在，属既有配置自检输出），与 §2 各 boot 命令的退出码/输出判据无关，不作为本批判据。
6. **读数版本口径**：Boot A–D/F/G 读数为含 `keepcaps` + `O_DIRECTORY` 修复的镜像（5 155 432 B，提交 `83c72b8`）
   实跑结果；Boot E 为再含 fork cwd 继承修复的最终镜像（5 155 480 B，实现二 `6109567`）重跑结果。cwd 修复只涉及 fork
   子进程的相对路径解析（rsync receiver），不改变 A–D/F/G 判据内任何命令的路径/结果，故未重跑其余 6 个 boot。
7. **`E_rsync_cat` 冻结判据路径假设有误（rsync 语义），冻结命令与 §2 数值不改**：冻结命令
   `rsync -r /mnt/ram/srcdir /mnt/ram/dst`（源无尾斜杠、`/mnt/ram/dst` 不存在）在 rsync 3.5.2 下实际落点是
   `/mnt/ram/dst/srcdir/t.txt`（目标下建与源同名的 `srcdir` 子目录），不是 `/mnt/ram/dst/t.txt`；主机
   rsync 3.5.2 同命令实测一致（`rsync -r srcdir dst` → `dst/srcdir/t.txt`；只有带尾斜杠 `rsync -r srcdir/ dst`
   才落 `dst/t.txt`），第二轮 rsync 报错里的接收端相对名 `srcdir/.t.txt.XXXXXX` 也印证其目标目录是
   `dst/srcdir`。冻结判据的 `cat /mnt/ram/dst/t.txt` 因此必然失败；新增诊断用例 `E_rsync_cat_diag`
   （`cat /mnt/ram/dst/srcdir/t.txt`）验证真实落点，输出 `rsync-ok`（9 bytes）。不改冻结命令与 §2 数值，
   Boot E 按冻结口径报 4/5，另附诊断 1 条 PASS。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **构建与几何自证**：动态档镜像按 T132/T133/T134 同组参数重编（`WIN_VA=0x120000000`、`EXTRA_CFLAGS` 含
   `-DARKRTOS_USE_DYNLOAD=1 -DARKRTOS_LINUX_ABI_SYSSTAT=1 -DARKRTOS_USE_PAGING_FILEMAP=1
   -DARKRTOS_USE_PAGING_DEMAND=1 -DARKRTOS_USE_LINUX_SCHED=1 -DARKRTOS_USE_LWIP=1
   -DARKRTOS_USE_LINUX_SOCKET=1 -DARKRTOS_USE_LINUX_FORK=1 -DARKRTOS_USE_LINUX_FUTEX=1
   -DARKRTOS_USE_LINUX_SELECT=1 -DARKRTOS_USE_USHELL_ISO=0 -DARKRTOS_USE_PAGING_COW=1
   -DARKRTOS_USE_LINUX_THREAD=1 -Os` 与 T132 探针头 `interp_root_probe.h`：
   `ARKRTOS_ELF_INTERP_ROOT "/mnt/ram"`、`ARKRTOS_QEMU_APP_SIZE 0x20000000u`、
   `ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、`ARKRTOS_ELF_INTERP_SIZE 0x80000u`、栈 768 KB、
   argv 192 KB）：0 Warning、`EXIT=0`；`tools/kconfig/genboard.py --board qemu_loongarch64 --check`
   输出 `is up to date`，生成头含 `#define CHIP_RAM_SIZE (24 * 1024 * 1024)`；`build/qemu_loongarch64/
   ldconsts.h` 的 `CHIP_RAM_SIZE` = 25165824；`readelf` 读镜像 `__ram_end = 0x01c00000` 且
   `__bss_end + 0x10000 <= 0x01c00000`；同参数短 boot 串口含 `[FS] blk ram0 found=1 init=1 size=16777216
   erase=4096`、`[FS] format rc=0`、`[FS] vfs_init rc=0`、`[FS] cap write rc=0 bytes=655360 read len=655360
   -> match`、`[FS] PASS`。
2. **7 个 boot 实跑（全正向命令 exit 0；每个 boot 末尾 `lxstat` 读数 `enosys=0 efault=0`；
   命令前缀 `exec LD_LIBRARY_PATH=/mnt/ram ` 下文简写为 `E `，其余环境变量按列写出）**：
   - **Boot A（13 238 329 B；先 `rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64`；含 busybox 与 srcdir/t.txt）**：
     `E /mnt/ram/pstree -V`、`E /mnt/ram/killall -V`、`E /mnt/ram/fuser -V`、`E /mnt/ram/peekfd -V`、`E /mnt/ram/prtstat -V` → 输出含 `23.7`；
     `E /mnt/ram/ncdu --version` → 输出含 `1.22`；
     `E /mnt/ram/lsusb -V` → 输出含 `019`；
     `E /mnt/ram/envsubst --version`、`E /mnt/ram/gettext --version`、`E /mnt/ram/ngettext --version` → 输出含 `1.0`；
     `E /mnt/ram/tempfile --version`、`E /mnt/ram/run-parts --version`、`E /mnt/ram/ischroot --version` → 输出含 `5.24`；
     `E /mnt/ram/lscpu -V`、`E /mnt/ram/blkid -V`、`E /mnt/ram/dmesg -V`、`E /mnt/ram/more -V`、`E /mnt/ram/flock -V`、`E /mnt/ram/getopt -V`、`E /mnt/ram/logger -V`、`E /mnt/ram/setsid -V`、`E /mnt/ram/taskset -V`、`E /mnt/ram/whereis -V`、`E /mnt/ram/fallocate -V`、`E /mnt/ram/mountpoint -V`、`E /mnt/ram/ionice -V` → 输出含 `util-linux 2.42.4`；
     `E /mnt/ram/strace -V` → 输出含 `7.3`；
     `E /mnt/ram/iostat -V`、`E /mnt/ram/mpstat -V`、`E /mnt/ram/pidstat -V` → 输出含 `12.7.5`；
     `E /mnt/ram/getopt -o ab: -- -b v` → exit 0 且输出含 `-b 'v' --`；
     `E /mnt/ram/busybox sh -c 'A=42; echo v=$A | /mnt/ram/envsubst'` → exit 0 且输出含 `v=42`；
     `E /mnt/ram/ncdu -o /mnt/ram/n.out /mnt/ram/srcdir` → Ark shell `cat /mnt/ram/n.out` → 命令 exit 0；`cat` 输出含 `t.txt` 与 `ncdu`；
   - **Boot B（8 655 928 B；先 `rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64`）**：
     `E /mnt/ram/lsblk -V`、`E /mnt/ram/findmnt -V`、`E /mnt/ram/lslocks -V`、`E /mnt/ram/prlimit -V`、`E /mnt/ram/namei -V`、`E /mnt/ram/chrt -V`、`E /mnt/ram/choom -V`、`E /mnt/ram/hardlink -V` → 输出含 `util-linux 2.42.4`；
   - **Boot C（11 280 376 B；先 `rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64`；含 elfin/libt.a/t_sha.txt）**：
     `E /mnt/ram/readelf --version`、`E /mnt/ram/objdump --version`、`E /mnt/ram/nm --version`、`E /mnt/ram/ar --version`、`E /mnt/ram/strings --version`、`E /mnt/ram/strip --version`、`E /mnt/ram/objcopy --version`、`E /mnt/ram/size --version`、`E /mnt/ram/addr2line --version`、`E /mnt/ram/c++filt --version`、`E /mnt/ram/ranlib --version`、`E /mnt/ram/ld --version`、`E /mnt/ram/as --version` → 输出含 `2.47.50.20261212`；
     `E /mnt/ram/readelf -h /mnt/ram/elfin` → exit 0 且输出含 `Machine:` 与 `LoongArch`；
     `E /mnt/ram/ar t /mnt/ram/libt.a` → exit 0 且输出含 `t.o`；
     `E /mnt/ram/nm /mnt/ram/libt.a` → exit 0 且输出含 `tmain`；
     `E /mnt/ram/size /mnt/ram/libt.a` → exit 0 且输出含 `t.o`；
     `E /mnt/ram/strings /mnt/ram/t_sha.txt` → exit 0 且输出含 `hello ark`；
     `E /mnt/ram/c++filt _Z3fooi` → exit 0 且输出含 `foo(int)`；
   - **Boot D（11 811 832 B；先 `rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64`）**：
     `E /mnt/ram/ip -V` → 输出含 `iproute2-7.3.0`；
     `E /mnt/ram/ss -V` → 输出含 `iproute2-7.3.0`；
     `E /mnt/ram/ping -V` → 输出含 `iputils 20250605`；
     `E /mnt/ram/lsof -v` → 输出含 `4.99.7`；
   - **Boot E（14 185 521 B；先 `rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64`；含 srcdir/t.txt）**：
     `E /mnt/ram/rsync --version` → 输出含 `3.5.2`；
     `E /mnt/ram/screen --version` → 输出含 `5.0.2`；
     `E /mnt/ram/rsync -r /mnt/ram/srcdir /mnt/ram/dst` → Ark shell `cat /mnt/ram/dst/t.txt` → rsync exit 0；`cat` 输出含 `rsync-ok`；
   - **Boot F（10 502 416 B；先 `rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64`）**：
     `E /mnt/ram/ccache --version` → 输出含 `4.14.4`；
     `E /mnt/ram/ipcs -V`、`E /mnt/ram/ipcrm -V`、`E /mnt/ram/ipcmk -V`、`E /mnt/ram/linux64 -V`、`E /mnt/ram/mcookie -V`、`E /mnt/ram/setarch -V`、`E /mnt/ram/setpriv -V` → 输出含 `util-linux 2.42.4`；
   - **Boot G（14 759 624 B；先 `rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64`）**：
     `E /mnt/ram/lspci --version`、`E /mnt/ram/setpci --version` → 输出含 `3.15.0`；
     `E /mnt/ram/fstrim -V`、`E /mnt/ram/lsipc -V`、`E /mnt/ram/findfs -V` → 输出含 `util-linux 2.42.4`；
3. **反假绿（冻结 4 条，不得挂死、不得静默成功）**：
   - Boot A：`exec /mnt/ram/ncdu --version`（去 `LD_LIBRARY_PATH`）→ exit 127 且输出含 `cannot open shared object file`；
   - Boot C：`exec /mnt/ram/readelf --version`（去 `LD_LIBRARY_PATH`）→ exit 127 且输出含 `cannot open shared object file`；
   - Boot E：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/rsync -r /mnt/ram/no_such /mnt/ram/dst2` → 非 0 且
     输出含 `No such file or directory`；
   - Boot D：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ip nosuchobj` → 非 0 且输出含 `nosuchobj`。
4. **局部检查**：若本批改动内核/Linux ABI 源码，改动/新增 TU 过 `tools/warn_gate.py` 输出 `WARN-GATE OK`
   （0 Warning），受影响宿主测试（`test_linux_abi_host` 等）rc 0、0 failed；`tools/kconfig/genboard.py
   --board qemu_loongarch64 --check` 通过；`ci_gate.check_encoding_eol()`、`ci_gate.check_doc_index()` 通过；
   未跑全量 `ci_gate`/`coverage_gate.py`（须用户明确许可），未改门禁脚本、覆盖率基线、档位集合。
5. **提交流程**：判据冻结提交只含本判据 + `docs/README.md`/`docs/README.en.md` 索引行；实现提交含本批必要
   源码/测试改动（若无改动则无此提交）；回填提交含 §4 + `docs/已知限制.md`/`.en.md` + 路线图 1 行 +
   `docs/欠账盘点.md`（blob 法）+ README 中英同步（如需要）；逐文件 `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 主仓：本批预期不改源码；若实跑暴露 Linux ABI/syscall 缺口，按判据修复并附宿主断言（在 §4 登记）。
- 局部验证读数（临时件不入库）：动态档镜像构建（0 Warning/`EXIT=0`）、几何自证、7 个 boot 串口日志与退出码
  读数、4 条反假绿、`genboard --check`、编码/换行/索引检查（及如有改动的 `warn_gate`/宿主测试）。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/Linux二进制100%兼容-口径与路线图.md` 1 行；
  `docs/欠账盘点.md`（blob 法）；`docs/README.md`/`.en.md` 索引行补读数摘要。

## 4. 实现附记（读数回填，不改 §2 判据数值）

### 4.1 实现改动

- `kernelsrc/src/arkrtos_linux_abi.c`（提交 `83c72b8`）：
  - `lx_prctl` 新增 `PR_SET_KEEPCAPS(8)` / `PR_GET_KEEPCAPS(7)` 每进程旗标（0/1 合法，>1 `-EINVAL`，fork 继承、
    exec 清零），补齐 iputils `ping` 的 `limit_capabilities()` 依赖；
  - `lx_open_core` 对非目录对象带 `O_DIRECTORY` 返回 `-ENOTDIR`（rsync 3.5.2 sender 打开叶节点探目录原误报 EISDIR）。
- `kernelsrc/src/arkrtos_linux_abi.c`（提交 `6109567`）：`lx_proc_fork_child()` 在 `pslot >= 0` 分支把父进程 `cwd`
  复制给子进程（`lx_copy_str(s_proc[slot].cwd, LX_PATH_MAX, s_proc[pslot].cwd)`，Linux `copy_fs` 同义）；原先
  `lx_proc_zero()` 把子进程 cwd 复位成 `/`，rsync receiver 子进程用相对名 `srcdir/.t.txt.XXXXXX` mkstemp 落到
  `/srcdir` 报 ENOENT。
- `kernelsrc/tests/test_linux_abi_host.c`：`prctl` KEEPCAPS 6 条断言 + `openat(O_DIRECTORY)` 2 条断言（`83c72b8`）；
  T13 fork 块内 fork cwd 继承 6 条断言（`6109567`：父 `chdir("/mnt/ram/dst")` 后 `clone(0)`，父子 `getcwd` 均为
  `/mnt/ram/dst`）。
- 其余不动：未改板级几何、Kconfig/defconfig、门禁脚本、覆盖率基线、档位集合。

### 4.2 提交链

- 判据冻结 `4d30df4` → 实现一（prctl KEEPCAPS、`open` O_DIRECTORY→-ENOTDIR、宿主断言 8 条）`83c72b8` →
  实现二（fork 子进程继承父 cwd、宿主断言 6 条）`6109567` → 回填提交（本提交）。

### 4.3 构建与几何自证

- 动态档镜像按 §2.1 同组参数重编（`build_t135.sh`）：`build_t135.log` 0 处 warning、`EXIT=0`；产物
  `build/qemu_loongarch64/ark_qemu_la64.elf` 5 155 480 B（12-30 16:35）。
- `genboard.py --board qemu_loongarch64 --check` → `is up to date`；`build/qemu_loongarch64/ldconsts.h` 的
  `CHIP_RAM_SIZE` = `0x01800000`（25 165 824）。
- 镜像 `readelf -sW`：`__ram_end = 0x01c00000`，`__bss_end = 0x01a6a970`，`__bss_end + 0x10000 = 0x01a7a970
  <= 0x01c00000`（余 0x185690，约 1.52 MiB）。
- 读数镜像口径：Boot A–D/F/G 为含 keepcaps + O_DIRECTORY 的 5 155 432 B（`83c72b8`）镜像读数；Boot E 为再含
  fork cwd 继承的最终 5 155 480 B（`6109567`）镜像重跑读数（§1.3-6）。

### 4.4 短 boot 自证与局部宿主检查

- 短 boot（`shortboot.log`）：串口含 `[FS] blk ram0 found=1 init=1 size=16777216 erase=4096`、`[FS] format rc=0`、
  `[FS] vfs_init rc=0`、`[FS] write rc=0 read rc=0 len=17 -> match`、`[FS] cap write rc=0 bytes=655360 read
  len=655360 -> match`、`[FS] PASS`（另有既有噪声 `[fork] FAIL: 29 checks failed` 等，见 §1.3-5）。
- `tools/warn_gate.py`（`warn_gate.log`）：`WARN-GATE OK`（322 个宿主可编 TU、零告警），`RC=0`。
- 宿主 linuxabi 档（`ci_gate.check_linux_abi_host()`，`host_check.log`）：`RC=0`，
  `LINUX-ABI HOST OK 15243 checks, 0 failed`。
- 手工编 `linuxabifork` 档（含 T135 6 条 cwd 断言）：交付当时读数 `LINUX-ABI HOST FAIL 20/17920`，
  20 条 FAIL 是 T135 新增断言块未还原夹具 `g_stat_mode`（为 chdir 把 stat 说成目录）导致后续 T13
  fcntl 锁用例的 fd 被当目录、`F_SETLK` 回 `-EINVAL`，已由 `facd534` 修复（见 §4.12）；修后
  `LINUX-ABI HOST OK 17920 checks, 0 failed`。

### 4.5 Boot A 读数

上传（puts）46 项 13 238 329 B（含 busybox 985 688 B 与 srcdir/t.txt），`ELAPSED=1585.1s`；冻结 35 条 34 PASS、
1 FAIL（`A_peekfd`，见 §1.3-2）：

| 命令 | 结果 |
|---|---|
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/pstree -V`、`killall`、`fuser`、`prtstat` | exit 0，均输出 `(PSmisc) 23.7`（fuser 伴 `Cannot find socket's device number.` / `Cannot open /proc/net/unix` 告警但 exit 0） |
| `.../peekfd -V` | exit 1，输出 `peekfd (PSmisc) 23.7`（上游 `return 1`，见 §1.3-2） |
| `.../ncdu --version` | exit 0，`ncdu 1.22` |
| `.../lsusb -V` | exit 0，`lsusb (usbutils) 019` |
| `.../envsubst --version`、`gettext --version`、`ngettext --version` | exit 0，均含 `1.0` |
| `.../tempfile --version`、`run-parts --version`、`ischroot --version` | exit 0，输出 `tempfile 5.24`、`Debian run-parts program, version 5.24`、`Debian ischroot, version 5.24` |
| 13 个 util-linux 子命令 `-V`（lscpu/blkid/dmesg/more/flock/getopt/logger/setsid/taskset/whereis/fallocate/mountpoint/ionice） | exit 0，均 `… from util-linux 2.42.4` |
| `.../strace -V` | exit 0，含 `7.3` |
| `.../iostat -V`、`mpstat -V`、`pidstat -V` | exit 0，`sysstat version 12.7.5` |
| `.../getopt -o ab: -- -b v` | exit 0，输出 `-b 'v' --` |
| `.../busybox sh -c 'A=42; echo v=$A \| /mnt/ram/envsubst'` | exit 0，输出 `v=42` |
| `.../ncdu -o /mnt/ram/n.out /mnt/ram/srcdir` → shell `cat /mnt/ram/n.out` | exit 0；`cat` 输出含 `"progname":"ncdu","progver":"1.22"`、`"name":"t.txt"`、`136 bytes` |
| 反假绿 `exec /mnt/ram/ncdu --version`（去 `LD_LIBRARY_PATH`） | exit 127，`libncursesw.so.6: cannot open shared object file: No such file or directory` |

`lxstat: handled=3 enosys=0 efault=0 other=10`（每条命令后采样共 36 次，全部 `enosys=0 efault=0`）。

### 4.6 Boot B 读数

上传 20 项 8 655 928 B，`ELAPSED=1023.5s`，8/8 PASS：

| 命令 | 结果 |
|---|---|
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lsblk -V`、`findmnt`、`lslocks`、`prlimit`、`namei`、`chrt`、`choom`、`hardlink -V` | exit 0，均 `… from util-linux 2.42.4`（hardlink 另含 `features: reflink, ftw_skip_subtree`） |

`lxstat: handled=29 enosys=0 efault=0 other=2`（9 次采样全部 `enosys=0 efault=0`）。

### 4.7 Boot C 读数

上传 28 项 11 280 376 B（含 elfin 929 656 B、libt.a 1 430 B、t_sha.txt 10 B），`ELAPSED=1536.3s`，20/20 PASS：

| 命令 | 结果 |
|---|---|
| 13 个 binutils 程序 `--version`（readelf/objdump/nm/ar/strings/strip/objcopy/size/addr2line/c++filt/ranlib/ld/as） | exit 0，均含 `2.47.50.20261212` |
| `.../readelf -h /mnt/ram/elfin` | exit 0，输出含 `ELF64`、`Machine:`、`LoongArch` |
| `.../ar t /mnt/ram/libt.a` | exit 0，输出 `t.o` |
| `.../nm /mnt/ram/libt.a` | exit 0，输出 `0000000000000000 T tmain` |
| `.../size /mnt/ram/libt.a` | exit 0，输出 `96 0 0 96 60 t.o (ex /mnt/ram/libt.a)` |
| `.../strings /mnt/ram/t_sha.txt` | exit 0，输出 `hello ark` |
| `.../c++filt _Z3fooi` | exit 0，输出 `foo(int)` |
| 反假绿 `exec /mnt/ram/readelf --version`（去 `LD_LIBRARY_PATH`） | exit 127，`libctf-nobfd.so.0: cannot open shared object file: No such file or directory` |

`lxstat: handled=3 enosys=0 efault=0 other=10`（21 次采样全部 `enosys=0 efault=0`）。

### 4.8 Boot D 读数

上传 25 项 11 811 832 B，`ELAPSED=1277.3s`，5/5 PASS：

| 命令 | 结果 |
|---|---|
| `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ip -V` | exit 0，`ip utility, iproute2-7.3.0, libbpf 1.7.0`（伴 `Couldn't find runtime libbpf version - falling back to compile-time value!` 告警） |
| `.../ss -V` | exit 0，`iproute2-7.3.0` |
| `.../ping -V` | exit 0，`ping from iputils 20250605` |
| `.../lsof -v` | exit 0，`revision: 4.99.7` |
| 反假绿 `.../ip nosuchobj` | exit 1，输出含 `nosuchobj` 与 `Cannot open netlink socket: Address family not supported by protocol` |

`lxstat: handled=122 enosys=0 efault=0 other=12`（6 次采样全部 `enosys=0 efault=0`）。

### 4.9 Boot E/F/G 读数

- **Boot E**（14 185 521 B，20 项；最终 ELF `6109567` 单独重跑 `bootE.log`/`bootE_results.json`，
  `ELAPSED=1747.8s`，冻结 5 条 4 PASS + 1 FAIL，另附诊断 1 条 PASS）：
  - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/rsync --version` exit 0，`rsync  version 3.5.2  protocol version 33`；
  - `.../screen --version` exit 0，`Screen version 5.0.2 (build on 2026-08-25 08:57:57)`；
  - `.../rsync -r /mnt/ram/srcdir /mnt/ram/dst` exit 0，600 ms，无报错输出；
  - 冻结 `cat /mnt/ram/dst/t.txt` → `cat: FAILED (-1: no such file or mount)`（rsync 落点为
    `dst/srcdir/t.txt`，见 §1.3-7）；
  - 诊断 `cat /mnt/ram/dst/srcdir/t.txt` → 输出 `rsync-ok`（`9 bytes`），PASS；
  - 反假绿 `.../rsync -r /mnt/ram/no_such /mnt/ram/dst2` exit 23，输出含 `No such file or directory (2)` 与
    `rsync error: some files/attrs were not transferred ... (code 23) at main.c(1416) [sender=3.5.2]`；
  - `lxstat: handled=346 enosys=0 efault=0 other=17`（7 次采样全部 `enosys=0 efault=0`）。
- **Boot F**（10 502 416 B，21 项；`ELAPSED=1219.7s`，冻结 9 条 8 PASS + 1 FAIL，另附诊断 1 条 PASS）：
  `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ccache --version` exit 1，`ccache: error: Could not determine home
  directory from $HOME or getpwuid(3)`（§1.3-3）；诊断 `F_ccache_home`（加 `HOME=/mnt/ram`）exit 0，输出
  `ccache version 4.14.4`；`ipcs/ipcrm/ipcmk/linux64/mcookie/setarch/setpriv -V` 全 exit 0，均
  `… from util-linux 2.42.4`；`lxstat: handled=42 enosys=0 efault=0 other=12`（10 次采样全部 `enosys=0 efault=0`）。
- **Boot G**（14 759 624 B，21 项；`ELAPSED=1565.1s`，5/5 PASS）：`lspci --version`、`setpci --version` exit 0，
  均 `… version 3.15.0`；`fstrim -V`、`lsipc -V`、`findfs -V` exit 0，均 `… from util-linux 2.42.4`；
  `lxstat: handled=42 enosys=0 efault=0 other=2`（6 次采样全部 `enosys=0 efault=0`）。

### 4.10 反假绿、局部检查与偏离边界登记

- **反假绿 4 条全达成**：Boot A 去 `LD_LIBRARY_PATH` 的 ncdu exit 127 且含 `libncursesw.so.6`；Boot C 去
  `LD_LIBRARY_PATH` 的 readelf exit 127 且含 `libctf-nobfd.so.0`；Boot D `ip nosuchobj` exit 1 且含 `nosuchobj`
  与 netlink 报错；Boot E `rsync -r /mnt/ram/no_such /mnt/ram/dst2` exit 23 且含 `No such file or directory`。
  均未挂死、未静默成功。
- **局部检查**：`warn_gate` `WARN-GATE OK`（322 TU）；`genboard --check` up to date；`ci_gate.check_linux_abi_host()`
  → `LINUX-ABI HOST OK 15243 checks, 0 failed`；`ci_gate.check_encoding_eol()`、`ci_gate.check_doc_index()` 通过。
  交付当时手工 `linuxabifork` 档 17920 checks 中 20 条 T13 fcntl 锁 FAIL（交付时判作既有，后经旧测试文件对比
  证实是 T135 断言块引入，已 `facd534` 修复，见 §4.12）；交付时未跑全量 `ci_gate`/`coverage_gate.py`（未获许可）；
  未改门禁脚本、覆盖率基线、档位集合。
- **偏离与诚实边界**：
  1. 证据只到 QEMU L2，不是真板；不声称 100% 兼容，只声称 §2.2 与 §4 列出的命令与输出的实测结果；
  2. 应用测面按 §1.2-4：权限/设备类工具只测版本命令（及少数据定性功能命令）；`strace` 只 `-V`；`binutils`
     只 readelf/ar/nm/size/strings/c++filt 有功能命令，其余只 `--version`；`rsync` 只本地目录复制；`getopt`
     受 shell `exec` 8 token 上限；`envsubst` 管道靠 busybox `sh -c`；`ncdu` 只 `-o` JSON；`screen`/`ccache`
     只版本；
  3. 冻结判据 3 条因上游行为/环境装配/语义假设未达成并登记 §1.3：`A_peekfd`（上游 `return 1`）、`F_ccache`（无
     `HOME`/`/etc/passwd`）、`E_rsync_cat`（rsync 落点 `dst/srcdir/t.txt`，诊断 `E_rsync_cat_diag` 验证）；冻结
     命令与 §2 数值不改；
  4. 启动自检既有噪声 `[sec] FILTER FAIL`、`[dup] FAIL: 5 checks failed`、`[fork] FAIL: 29 checks failed`
     （§1.3-5），属既有配置自检输出，与本批判据无关；
  5. 读数镜像口径：A–D/F/G 为 5 155 432 B（`83c72b8`）镜像、E 为 5 155 480 B（`6109567`）最终镜像重跑
     （§1.3-6）；未重跑其余 6 个 boot；
  6. 临时脚本/日志/样本副本都在项目内临时目录（不入库，未获许可未删除任何文件）；仅 QEMU L2。

### 4.11 记后修复：rsync 三轮缺口链与 ping prctl（2026-12-30，不改 §2 判据数值）

- 首轮 Boot E `E_rsync_func` exit 23：`send_files failed to open "/mnt/ram/srcdir/t.txt": Is a directory (21)`
  → `lx_open_core` 加 `O_DIRECTORY` 非目录 `-ENOTDIR`（`83c72b8`）。
- 第二轮 exit 23：`mkstemp "/mnt/ram/dst/srcdir/.t.txt.XXXXXX" failed: No such file or directory (2)`（fork 子
  进程 cwd 被复位成 `/`）→ `lx_proc_fork_child` 继承父 cwd（`6109567`），第三轮 `E_rsync_func` exit 0。
- `ping -V` 首轮 `prctl: Invalid argument`（exit -1）→ 补 `PR_SET_KEEPCAPS`/`PR_GET_KEEPCAPS`（`83c72b8`），
  `D_ping` exit 0。
- Boot E 首轮 7 boot 并行启动自检超时 PRE-FAIL（§1.3-4），备份后单独重跑。
- 诊断定位 `E_rsync_cat` 为 rsync 落点假设错误（§1.3-7），重跑 Boot E（1747.8 s）得冻结 4/5 + 诊断 PASS。

### 4.12 记后修复与全量门禁复跑（2026-12-30，不改 §2 判据数值）

- 首轮全量（HEAD `fcd29cb`，WMI 进程树外，2026-12-30 19:24:15–19:46:17）`ci_gate --jobs 8 --timeout 2400`：
  `141 check(s) passed, 2 failed, 0 skipped (local profile)`：`linux-abi`（12 passed, 2 failed，缺 `[sig]` 与
  `parser-selfcheck` 读数）与 `coverage-host`（`COVERAGE-GATE FAIL: 1 处不达标`，唯坏项 `linuxabifork` 用例缺
  `LINUX-ABI HOST OK`：`LINUX-ABI HOST FAIL 20/17920`）。同轮全量 `coverage_gate` 模块门槛其余全 `ok`，
  13 档并集（去掉失败的 `linuxabifork` 档）`22618/22898 = 98.7772%`。
- `linuxabifork` 20 条 FAIL 根因（旧测试文件对照证实是 T135 自身引入，不是既有用例）：T135 fork cwd 断言块为
  `chdir("/mnt/ram/dst")` 把夹具 `g_stat_mode` 置成目录但未还原，同文件后续 T13 记录锁用例经 `open_as` 打开
  普通文件（不碰 `g_stat_mode`）时 fd 被当目录，`F_SETLK` 回 `-EINVAL`（`T13: 5 号在 [0,100) 加写锁: got -22
  want 0` 等 20 条）。对照：`83c72b8` 版测试文件 `LINUX-ABI HOST OK 17914 checks, 0 failed`，修复前
  `20/17920`。修法只改 `kernelsrc/tests/test_linux_abi_host.c`：断言块收尾补 `g_stat_mode = 0u;`（`facd534`），
  修后 `LINUX-ABI HOST OK 17920 checks, 0 failed`，T135 新增 6 条 cwd 断言保留。
- 修复后全量（HEAD `facd534`，WMI 进程树外，2026-12-30 19:51:24–20:13:18，ci 20 分 53 秒 + cov 1 分 01 秒）：
  - `ci_gate --jobs 8 --timeout 2400`：**`143 check(s) passed, 0 failed, 0 skipped (local profile)`**（首轮
    `linux-abi` 并行满载失败为间歇；本修复不涉信号/QEMU 代码，同负载全量复跑通过；`coverage-host` 83 个宿主
    模块 ok；`linux-abi` QEMU 15 checks + exit 7 + parser self-check 4/4 ok）；
  - `coverage_gate`（157 用例，`--jobs 8 --timeout 2400`）：**`COVERAGE-GATE OK  (83 个模块，行覆盖率均不低于基线)`**；
    `linuxabifork` 用例 94.32%（17428/18478）；13 档并集 `arkrtos_linux_abi` **`24492/24706 = 99.1338%`**
    （未覆盖 214 行）；基线 97.60 未改、未 `--update`、未改门禁脚本与档位集合。
