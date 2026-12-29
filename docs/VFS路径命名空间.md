# VFS：Linux 风格路径命名空间

**[简体中文](VFS路径命名空间.md) | English([VFS路径命名空间.en.md](VFS路径命名空间.en.md))**

> 对应提交 `f77b1b7`（上板验证与挂载窗口修复见文末「验证状态」）。
> **验证分档写清楚**：编译通过 / 主机测试通过 / 上板验证过。

## 为什么要有这一层

在这之前，内核里只有两种「名字」：

| 名字 | 入口 | 能做什么 |
|---|---|---|
| 设备名 | `arkrtos_dev_open("ttyS0")` | 开设备 |
| 卷内路径 | `arkrtos_fs_open_write("/a.txt")` | 读写 littlefs 里的文件 |

两者互不相通：设备不是路径，路径也到不了设备。App 想「打开这个路径」时，
得先知道那到底是设备还是文件，然后走两套不同的 API。

这一版把 [ark_vfs](../../../ark_vfs) 挂到内核上，所有资源落进同一棵树：

```
/            易失根（ramfs，掉电即失，放临时数据，下含 /tmp /etc /home /mnt /media）
/dev         设备注册表的镜像；/dev/ttyS0 可以直接按路径打开
/tmp         临时数据（根 ramfs 上的普通目录，不是独立挂载点）
/etc         配置（hostname 等）
/home        用户目录
/mnt/<名字>  持久卷（littlefs），由上层显式挂
/media       可移除介质挂载点（预留）
```

路径语义按 Linux 来：`//` 合并、`.` 去掉、`..` 按前面的段消化，越过根的 `..`
报错（`ARK_E_LOOP`）而不是悄悄折回根。挂载点用最长前缀匹配，所以
`/mnt/nor` 会遮住 `/` 覆盖的那一段。

## 组成

| 文件 | 角色 |
|---|---|
| `kernelsrc/components/ark_vfs/` | vendored 组件（上游：ark_vfs 仓库，源 commit 见该目录的 `VENDOR.md`——只在那里记一次，避免每次同步后这里过期） |
| `kernelsrc/src/arkrtos_vfs.c` | 门面：挂 `/` 与 `/dev`、挂/卸卷、读写删列 |
| `kernelsrc/src/arkrtos_vfs_lfs.c` | littlefs 桥：把 `arkrtos_fs` 接成 ark_vfs 的 fsdrv `"lfs"` |
| `kernelsrc/src/arkrtos_dev.c` | 新增 `arkrtos_dev_name_at()`：devfs 靠它枚举设备表 |
| `kernelsrc/include/arkrtos_vfs.h` | 内核侧唯一的公开面（shell 与 App 只看它） |

**为什么内核不直接 include `ark_vfs.h`**：ark_vfs 是外部组件、版本独立演进。
内核只经 `arkrtos_vfs.h` 这一层用它；将来 ark_vfs 换了 API，改的是这一层，
不是 shell、不是 App。

## 门面 API

```c
int32 arkrtos_vfs_init(void);                     /* 幂等；挂 / 与 /dev */
uint8 arkrtos_vfs_ready(void);
int32 arkrtos_vfs_mount_volume(dev, off, size, target);   /* 挂持久卷 */
int32 arkrtos_vfs_umount(target);
int32 arkrtos_vfs_mount_info(idx, out);
int32 arkrtos_vfs_mount_count(void);
int32 arkrtos_vfs_read_file(path, buf, max, out_len);     /* 读整个文件 */
int32 arkrtos_vfs_write_file(path, buf, len);             /* 写整个文件 */
int32 arkrtos_vfs_open_read(path);                        /* 流式读三件套 */
int32 arkrtos_vfs_read(fd, buf, len);
int32 arkrtos_vfs_close(fd);
int32 arkrtos_vfs_remove(path);
int32 arkrtos_vfs_list(dir, cb, arg);
const char *arkrtos_vfs_error_name(rc);
int32 arkrtos_vfs_app_sock_bind(const char *path);   /* 建命名 socket 节点 */
int32 arkrtos_vfs_app_sock_release(const char *path); /* 删命名 socket 节点 */
```

### 命名 socket 节点（AF_UNIX pathname 的落盘点，T87）

`ark_vfs` 核心自带一张小表（`ARK_VFS_MAX_SOCKS=8`）保存命名 socket 节点，不要求各文件系统支持特殊文件：

- `arkrtos_vfs_app_sock_bind(path)` / `ark_vfs_sock_bind(path)`：建节点；目标已被文件/目录/socket 占用 `ARK_E_EXIST`，父目录不存在 `ARK_E_NOENT`，父路径非目录 `ARK_E_NOTDIR`，只读挂载 `ARK_E_ROFS`，表满 `ARK_E_FULL`，编译裁掉 `ARK_E_NOSYS`。
- `stat` / `stat_meta` / `readdir` 报 `ARKRTOS_VFS_S_IFSOCK`（`0xC000`，默认权限 0777、size 0）；`open` 报 `ARK_E_NXIO`（`-16`），它不承载数据。
- `rename` / `chmod` / `chown` / `utimes` 对节点生效并保持类型位；`mkdir` 报 `ARK_E_EXIST`、`rmdir` 报 `ARK_E_NOTDIR`；`unlink` 与 `umount`（清掉属于该挂载点的节点）会回收节点和槽位。
- 开关：`ARK_VFS_ENABLE_SOCK_NODES`（默认 1；置 0 把节点表与全部节点路径编掉，公共入口返回 `ARK_E_NOSYS`）。
- Linux ABI 层：AF_UNIX pathname `bind` 落 VFS 节点，`unlinkat`/解绑释放；受 `LX_PATH_MAX=64`（含 NUL）约束，绝对路径超过 63 字符返回 `-ENAMETOOLONG`；抽象名不落 VFS。

错误一律用 ark_vfs 的负错误码，符号名由 `arkrtos_vfs_error_name()` 附加；
**报告时数字永远保留**，符号只是附加说明。

## 挂载点是「谁知道」的问题

内核知道**设备注册表**（所以 `/dev` 归它），不知道**哪块设备上的哪个偏移
放着文件系统**——那是板级布局知识。所以：

- `/` 给一块不依赖硬件的易失根（ramfs，临时数据放 `/tmp`）；
- 持久卷留一个显式入口 `arkrtos_vfs_mount_volume()`，由板级或 shell 下令。

挂载**不格式化**。卷没格式化就返回 `ARK_E_IO`，不会顺手擦掉别人的数据——
格式化是破坏性动作，得有人明确下令。

## 开机时序

`example/*/Core/Src/main.c` 在**启动任何镜像之前**拉起命名空间，理由是
命名空间的意义就在这里：App 应该能从第一行就 `open("/dev/uart0")`，
而不是等谁想起来去初始化它。失败不致命（控制台和镜像都还在），但会记日志，
错误名会告诉你是哪一层拒绝的。

## shell 命令

| 命令 | 说明 |
|---|---|
| `mount` | 列出挂载点 |
| `mount <target>` | 把**板载默认卷**（`ARKRTOS_FS_DEV_NAME/BASE/SIZE`）挂到 `<target>` |
| `mount <dev> <off> <size> <target>` | 挂 `<dev>` 上的一段窗口（`size 0` = 到设备末尾） |
| `umount <target>` | 卸一个挂载点 |
| `ls [path]` | 列目录，默认 `/` |
| `cat <path>` | 打印文件（不可打印字节转义成 `\xNN`） |
| `rm <path>` | 删文件 |

与既有 `fs` 命令的分工：`fs` 管**一个卷**（挂 / 格式化 / 卷内读写），
上面这组走的是**命名空间**。名字照 Linux 来——`ls` / `cat` / `mount` 已经是
人人都懂的意思。

### `size 0` 不等于「板子的那个卷」

`size 0` 的字面意思是**到设备末尾**。这是一块 16 MiB NOR，所以
`mount nor0 0 0 /mnt/nor` 说的是「从 0 到 16 MiB」；而这块板上的默认卷是
4 MiB（`ARKRTOS_FS_SIZE`）。两个窗口不是同一个，littlefs 会读盘上的超级块、
发现 `block_count` 对不上，回 `LFS_ERR_INVAL(-22)`。

想挂「板子上那个卷」就写 `mount /mnt/nor`，别用四个参数去凑一个窗口。
四个参数的形态是给**别的窗口**用的（分区、第二个区段），那时窗口宽度由你
自己负责写对；写不对不是静默降级，是当场报错，日志里会带上请求的窗口和
littlefs 的原始错误码：

```
[E][vfs:250] arkrtos_fs_mount(nor0, off=0, size=16777216) failed: last_error=-22 (LFS_ERR_INVAL)
mount: FAILED (-11: backend error)
```

### 已挂着一个卷时，窗口要对得上

`arkrtos_fs` 只有一个卷。如果它已经挂着一个卷（例如 App 开机时通过 SVC
把它拉起来过），而这次请求的 `dev/off/size` 和它**不是同一个窗口**，那就
**拒绝**（`ARK_E_EXIST`）而不是静默复用它：

```
[E][vfs:266] a different volume is already mounted: nor0 off=0 size=4194304 (asked for nor0 off=0 size=16777216)
mount: FAILED (-7: already exists)
```

窗口一致时复用（这是 App 与 shell 共享同一个卷的正常路径）。之所以要
卡这一道：静默复用会把 `dev/off/size` 整个丢掉，于是同一句 `mount` 在
「卷已挂」和「卷未挂」两种状态下给出**不同的几何**，而两种状态在命令行
上看起来一模一样——那是最难查的一类错答案。

## 功能开关

`kernelsrc/include/arkrtos_features.h`：

| 开关 | 默认 | 作用 |
|---|---|---|
| `ARKRTOS_USE_VFS` | 1 | 门面 + ark_vfs 组件 + shell 那 5 条命令 |
| `ARKRTOS_USE_VFS_LFS` | 1 | littlefs 桥（`/mnt` 下的持久卷） |

依赖写死成 `#error`：`ARKRTOS_USE_VFS` 要 `ARKRTOS_USE_BLK`，
`ARKRTOS_USE_VFS_LFS` 要 `ARKRTOS_USE_FS`。

**关掉功能 ≠ 报故障**，两者必须分得开：

- 端口两个 `.c` 编成空翻译单元（`nm` 上零符号）；
- 门面所有入口返回 `ARKRTOS_VFS_ENOSYS`（值与 `ARK_E_NOSYS` 同，有静态断言盯着），
  而不是让调用方在链接期撞 undefined；
- `main.c` 那个拉起块整段被 `#if` 包住——否则关掉 VFS 的构建每次开机会打一条
  「arkrtos_vfs_init failed: -12」，把「按需关闭」报成「启动失败」。

## 验证状态

**编译通过**（主机 `armclang -fsyntax-only` 零告警 + Keil 全量）：

| 板 | 结果 | Code |
|---|---|---|
| F427 | 0 Error / 1 Warning（唯一告警是基线 `arkrtos_context.S` A1581W） | 92206 → **103070** |
| F401 | 0 Error / 1 Warning（同上） | 86222 → — |

> **2026-11-12 订正**：上表 F401 的 `Code 86222` 是 VFS 投产时那次构建的读数，不能当成当前值。
> 其后 F401 工程一直**没收录** `arkrtos_mempool.c` / `arkrtos_utest.c` / `arkrtos_utest_cases.c`
> （F427 有），之前靠链接期 `L6218E` 之外的路径没暴露，直到 2026-11-12 全量构建才撞上。
> 补齐三个源 + `MDK_TRACE_SWD_BYTES` 8192→4096 + `-DARKRTOS_USE_UTEST=0 -DARKRTOS_USE_PROCFS=0`
> （Flash 需 139,948 B > 131,072 B，缺 8,876 B）之后复验：
> `Code=116006 RO-data=13034 RW-data=476 ZI-data=53472`，**0 Error / 1 Warning**（唯一告警仍是
> `arkrtos_context.S` 的 A1581W 填充）；ROM 余量 1,556 B、RAM 余量 3,396 B。
> 结论口径：**仅编译通过（Keil 全量链接），未上板验证 F401**。

裁剪组合也各自编过：`-DARKRTOS_USE_VFS_LFS=0`、`-DARKRTOS_USE_VFS=0 -DARKRTOS_USE_VFS_LFS=0`。

**主机测试通过**（在 ark_vfs 仓库里）：核心 161 checks + Ark RTOS 端口 70 checks，
共 231，全绿，`-Wall -Wextra -Werror` 干净。

**上板验证过**（F427，USART1/COM3，固件 `Code=103070`）：

| 验的东西 | 设备原样回显 |
|---|---|
| 命名空间 | `mount` → `/dev`(devfs) + `/`(ramfs) + `/mnt/nor`(lfs, rw) |
| `/dev` 枚举 | `ls /dev` → led0 / led1 / led2 / ttyS0 / BLED |
| 持久卷挂载 | `mount /mnt/nor` → `[I][vfs:291] volume nor0 mounted at /mnt/nor` |
| 卷内列目录 | `ls /mnt/nor` → 9 entries（含 `keep.txt` 15 B） |
| 卷内读文件 | `cat /mnt/nor/keep.txt` → `persistent-data` / `15 bytes` |
| 卷内新建（卷根） | `touch /mnt/nor/c3gate.txt` → `ls /mnt/nor` 里出现 `c3gate.txt 0` |
| 卷内新建（子目录） | `touch /mnt/nor/va/c3gate.txt` → 子目录里同样出现 0 B 文件（同一个卷，不是「只能落卷根」） |
| 父目录不存在 | `touch /mnt/nor/c3nodir/x.txt` → `-1: no such file or mount`，日志写 `parent directory missing`；**不是** `-11: backend error` |
| 窗口过大被拒 | `mount nor0 0 0 /mnt/nor` → `-11: backend error`，日志带 `size=16777216` |
| 已挂载时窗口不符 | `mount nor0 0 0 /mnt/nor` → `-7: already exists`，日志写明两边窗口 |
| 错误路径 | `ls\|cat\|rm /mnt/nor/nosuch` → `-1: no such file or mount` |
| 目录当文件读 | `cat /` → `-5: is a directory` |
| 字符设备读 | `cat /dev/LED` → `-11: backend error`（驱动拒绝，不是 EOF） |
| 卸载 | `umount /mnt/nor` → 成功，`mount` 回到两行 |

### 新建文件失败时，原因不许混成 backend error

`O_CREAT` 走的路径有两步能失败，两步的原因必须分开报：

| 失败点 | 真实原因 | 应该报什么 |
|---|---|---|
| `stat` 说“没有这个条目” | 这是**正常**的新建前置，不是错 | 继续往下走成新建 |
| `open_write` 回 `LFS_ERR_NOENT` | 父目录不存在 | `-1: no such file or mount` |
| `open_write` 回其他 | 真的驱动/空间问题 | `-11: backend error` + 日志带原始码 |

第二行曾经和其它错误一起走 `ARK_E_IO`，于是 `/mnt/nor/nodir/x.txt` 报成
「backend error」——把「路径不存在」说成了「驱动出错」，而这种错报会把人
往错的方向带（去查 QSPI 驱动）。反过来也不能把整个失败都当 NOENT：那会
把真正的 I/O 故障说成路径写错了。

同一条契约还有一半在 `arkrtos_fs` 侧：`fs_stream_open()` 的每条失败返回都
必须写 `last_error`，否则桥读到的会是上一次的陈旧码，拿陈旧码做判断就等于
猜。

**上板验证过（并发）**：`example/stm32f427/app_sdk/APP_DEMO` 自检里的 `10c)` 一项把
三块任务压到同一条路径上——两个写者（本任务写 32 B 的 `'A'`、一个 pthread 写 48 B 的 `'B'`，
各 40 轮“写完重读复核”）加一个只读不写的第三方读者。判据是读者必须同时看到两种
**完整**载荷（`vfs.conc_saw_both`）——只看到一种就说明两个写者其实被串行化了，
其余断言不构成证据。F427 上两次干净开机自检 `pass=128 fail=0`，`vfs.conc_*` 六项全 OK，
同时 `sched: consistent`、`fault: no fault recorded`。

量尺寸时注意：POSIX 层的 pthread 池只有 `ARKRTOS_POSIX_THREAD_MAX`（默认 2）个槽，
所以“两写者 + 一读者”里必须有一块由 App 主任务充当，三块都开 pthread 会静默少一块
（第三个 `pthread_create` 失败，读者根本没跑）。

## 已知限制（说清楚做不到，不是静默降级）

1. `arkrtos_fs` 一个卷同时只允许一个写流。所以 `/mnt` 下第二个写 open 拿到
   `ARK_E_BUSY`，有写流在跑时读也 `BUSY`——读和写共享同一份文件缓存。
2. 一个内核只挂一个持久卷（`g_vol_target` 单槽），这是 `arkrtos_fs` 的限制，
   不是这一层加的。
3. `arkrtos_vfs_open_read()` 只放只读打开。写清一色走 `arkrtos_vfs_write_file()`；
   多一个半成品标志集只会让人以为那几种组合都试过了。
4. 只读挂载（`ro`）字段已经在 `mount_info` 里，但门面还没有「只读挂载」入口。
5. `mount <dev> <off> <size> <target>` 的窗口由调用者负责写对：窗口比盘上
   的卷大（常见于 `size 0`）会被 littlefs 拒绝，而不是被缩到实际卷大小。

## 上游文档（ark_vfs 仓库）

组件本身的设计与用法不在本文件里，看上游三篇（仓库已开源：
`https://gitee.com/xw19981010/ark_vfs`，本地 `D:/工作/git_project/ark_vfs`）：

| 文档 | 内容 |
|---|---|
| `docs/architecture.md` | 分层与各层能拿到什么、静态表与实测占用、路径与挂载解析、fd 表、递归锁只在边缘加、错误模型、核心刻意不做的事 |
| `docs/fsdrv.md` | fsdrv 逐项契约、能留 `NULL` 的部分、返回错误的六条规则、完整可编译的 `romfs` 示例、backend 契约、交活前检查清单 |
| `docs/porting.md` | limits/backend/hooks 三步 + 挂载、四种工具链编译配方、实测体积（核心+ramfs 约 14.5 KiB flash / 5.4 KiB .bss）、移植完成的判据分档 |

本文里的 `ARK_E_*`、`ark_vfs_fsdrv_t`、`ark_vfs_hooks_t` 等名字都指上游的公开面，
内核侧只经 `arkrtos_vfs.h` 用它。

## App 侧：文件类 POSIX 到这一层的映射

已做（SVC 0x1C sub 11..18）：App 写普通 POSIX，路径以 `/` 开头就走进来。
`open/read/write/lseek/close/stat/fstat/opendir/readdir/closedir/unlink` →
`arkrtos_path_*`，容量有限（fd 8 格、目录流 2 格）且表空时如实报 `EMFILE`/`ENOMEM`。
能力表与字段口径见 [POSIX与Windows兼容层说明.md](POSIX与Windows兼容层说明.md) §4.7，
试验件 `example/stm32f427/app_sdk/FS_DEMO/`（**上板验证过**：F427 固定槽 0 覆盖安装后
跑文件类 POSIX 自检，逐项 `ok`，结尾 `result : pass=32 fail=0`）。

## T133：文件系统能力演进（2026-12-29）

上游 `ark_vfs`（自有项目）三条提交 `0482e38`/`1c35d2c`/`4133cab` 已推 `origin master`，主仓同步副本
经 `tools/sync_ark_vfs.py` 扩 `COPY_MAP` 后为 16 文件（`VENDOR.md` 记源 commit）：

- **FAT12/16/32（读写）与 ext2（只读）两个 fsdrv**：`fsdrv/fat/ark_vfs_fat.{c,h}`（挂载/BPB 解析、
  FAT12/16/32 簇链、stat/open/read/write/seek/opendir/readdir/closedir/create/unlink/mkdir/rename/truncate、
  8.3 名读写与 LFN 可读、`format` 按卷大小选型，不支持 LFN 写与 exFAT）与 `fsdrv/ext2/ark_vfs_ext2.{c,h}`
  （超级块/块组/inode、直接与一/二/三级间接块、只读）。主仓 Kconfig 新增 `ARKRTOS_USE_VFS_FAT`/
  `ARKRTOS_USE_VFS_EXT2`（默认 n），qemu_loongarch64 板打开；VFS 新增 FAT/ext2 挂载入口；QEMU 加第二块
  4 MB RAM 盘 `ram1` 做 FAT16 格式化/挂载 `/mnt/fat`/写 `hi.txt` 读回自证（ext2 只宿主测试）。
- **`/proc` 重写为层次树**（上游 `ports/arkrtos/ark_vfs_procfs.c`）：保留原 5 个扁平文件，新增
  `/proc/<pid>/{stat,status,comm,cmdline,maps}`、`/proc/self`、`/proc/stat`、`/proc/loadavg`、
  `/proc/vmstat`、`/proc/filesystems`、`/proc/mounts`、`/proc/sys/kernel/{osrelease,ostype,version,hostname,pid_max}`、
  `/proc/net/{dev,route,tcp,udp}`；进程/任务来源经主仓 Linux ABI 层注册的钩子，无钩子时退化为任务表视图；
  全部只读。QEMU 读数：`/proc/self/stat` 53 字段、`/proc/filesystems` 含 `fat/ext2/lfs`。
- **littlefs 权限位与 mtime**：上游 `fsdrv/littlefs` 与主仓 `arkrtos_fs` + `arkrtos_vfs_lfs` 桥各自用同一个
  自定义 attr（magic + mode + mtime 8 字节）持久化，`chmod` 只改权限位、`utimes` 只改 mtime，默认
  `mtime=0` 与默认权限；**只报告与持久化，不做访问控制**（VFS 层无权限检查）。
- **`ARK_VFS_MAX_MOUNTS` 默认 4→8**，让 `/`、`/dev`、`/proc` + 数据卷（littlefs 12 MB + FAT 4 MB）同时挂得下。

##未做


- App 侧：socket / select **不走这一层**——它经 SVC `0x1E` 打到内核的 socket 服务
  （lwIP 2.1.3，起的是回环网卡），见 [socket与select兼容层.md](socket与select兼容层.md)
  与 [lwIP协议栈接入](lwIP协议栈接入.md)
- 组件升级：`tools/sync_ark_vfs.py --apply` 后跑一次全量编译即可
