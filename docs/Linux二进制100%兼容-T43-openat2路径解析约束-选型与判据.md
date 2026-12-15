# T43：openat2 路径解析约束——RESOLVE_BENEATH / IN_ROOT / NO_XDEV / CACHED（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

`lx_openat2` 目前只认 `RESOLVE_NO_MAGICLINKS(0x02) | RESOLVE_NO_SYMLINKS(0x04)`，
其余 resolve 位一律 `-EINVAL`（其中 `RESOLVE_NO_XDEV` 已被 T2b 作为「兑现不了」钉死）。
本批把 openat2 的路径解析约束做成**真实现**：
`RESOLVE_BENEATH(0x08)`、`RESOLVE_IN_ROOT(0x10)`、`RESOLVE_NO_XDEV(0x01)`、`RESOLVE_CACHED(0x20)`，
交给一个带「基目录 / 钳根 / 挂载点」记帐的路径解析变体，最终仍走原来的 `lx_open_core` 打开；
不改号表、不改 `openat`/`openat2` 以外任何 syscall 的路径解析（它们维持 `..` 到根钳住），
不动用户 WIP 文件。这是 T2b 之后的一次**边界升级**：旧断言
「openat2 RESOLVE_NO_XDEV 兑现不了 -EINVAL」随之改为验证 NO_XDEV 的真实行为
（本层 VFS 现在能借 `arkrtos_vfs_mount_count/info` 分清挂载点），文档如实记录。

选型前已在 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）上用小程序实测 Linux 行为
（base=`/tmp/oa2dir`，内含 `f` 与 `sub/s`）：
- `RESOLVE_BENEATH`：相对路径 `f` / `sub/s` / `sub/../f` 成功，`sub/..`（O_DIRECTORY）成功；
  `../f` → `-EXDEV(18)`；绝对路径 `/tmp/oa2dir/f`、`/`、`./../oa2dir/f` → `-EXDEV`；
  **坏 dirfd + 绝对路径 → `-EXDEV`（BENEATH 拒绝绝对路径先于 dirfd 校验）**；
  坏 dirfd + 相对 `f` → `-EBADF`；文件 fd 当 dirfd → `-ENOTDIR`；空路径 `""` → `-ENOENT`；
  缺失路径 → `-ENOENT`。
- `RESOLVE_IN_ROOT`：绝对路径 `/f` 按 dirfd 为根解释，成功；`../f`、`../../f`、`./../f`
  均在根处钳住，解析为 base/f 成功；`AT_FDCWD` + 绝对 `/tmp/oa2dir/f` 按 cwd 为根解释（实测 `-ENOENT`）；
  **坏 dirfd + 绝对 `/f` → `-EBADF`**；`/`（O_DIRECTORY）成功；`O_CREAT` 新建 `newf` 成功。
- `RESOLVE_BENEATH | RESOLVE_IN_ROOT` 同时 → `-EINVAL`。
- `RESOLVE_NO_XDEV(0x01)` 在无跨挂载路径上成功；`RESOLVE_CACHED(0x20)` 成功。
- 未知位 `0x40` → `-EINVAL`。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| `RESOLVE_BENEATH(0x08)` | 位被拒 → `-EINVAL` | **改（真实现）** | 要求相对路径：`path[0]=='/'` 直接 `-EXDEV`（在读/校验 dirfd 之前，对齐实测「坏 dirfd + 绝对路径 → EXDEV」）；空路径仍 `-ENOENT`；基准 = dirfd 目录（`AT_FDCWD` 用 cwd，坏 dirfd `-EBADF`，非目录 `-ENOTDIR`）；逐组件解析，`..` 试图弹出基准本身或更上 → `-EXDEV`；基准内 `sub/../f`、`sub/..` 合法 |
| `RESOLVE_IN_ROOT(0x10)` | 位被拒 → `-EINVAL` | **改（真实现）** | 根 = dirfd 目录（`AT_FDCWD` 用 cwd）；**绝对路径也要先校验 dirfd**（坏 dirfd `-EBADF`，对齐实测）；绝对路径按根解释（去掉前导 `/` 后从根走）；`..` 在根处钳住不越界（等价 `..` 在根处当成 `.`） |
| `RESOLVE_NO_XDEV(0x01)` | 位被拒 → `-EINVAL` | **改（真实现-挂载点记帐）** | 用新公开接口 `arkrtos_vfs_mount_count()` / `arkrtos_vfs_mount_info()` 求「起始点路径」与「解析结果路径」各自所在的最深挂载点，不一致 → `-EXDEV`；无 VFS 构建（count=0）所有路径同根，自然成立 |
| `RESOLVE_CACHED(0x20)` | 位被拒 → `-EINVAL` | **改（接受为提示位）** | 本层 VFS 全在内存里，没有 page cache 也没有「未命中就 `-EAGAIN`」这条路径；接受并正常查找（Linux 上它只是「只用缓存」的提示，命中时行为一致） |
| `RESOLVE_NO_MAGICLINKS(0x02)` / `RESOLVE_NO_SYMLINKS(0x04)` | 已接受 | **保持** | 本层 VFS 没有 symlink / magiclink，自然成立 |
| `RESOLVE_BENEATH | RESOLVE_IN_ROOT` 同开 | 未检 | **新增 `-EINVAL`** | 与 Linux `build_open_flags` 一致 |
| 未知 resolve 位（如 `0x40`、`0x100`） | 被拒 → `-EINVAL` | **保持 `-EINVAL`** | 与实测一致；校验在拷贝路径之前（同 `build_open_flags` 顺序） |
| `open_how.flags` 白名单 | 已收紧 | **不动** | 本批不扩 flag |
| 既有 size / E2BIG / 尾部 / EFAULT 判序 | 已实现 | **不动** | 判序：how 空/越界 `-EFAULT` → size<24 `-EINVAL` → 扩展 `-E2BIG`/`-EFAULT` → flags/resolve 白名单 `-EINVAL` → 拷路径 `-EFAULT` → 路径解析 |

### 1.2 诚实边界

1. **没有 symlink / magiclink**：`NO_SYMLINKS` / `NO_MAGICLINKS` 恒成立，`O_NOFOLLOW` 仍走原有开文件路径。
2. **NO_XDEV 只比较「起点所在最深挂载点」与「结果所在最深挂载点」**，不是在逐组件遍历时每碰到一个挂载点就判；
   由于本层挂载点不嵌套、没有 bind mount，且挂载点集合来自 `arkrtos_vfs_mount_info`（`/`、`/dev`、
   `/mnt/...` 卷），该近似与逐组件判定等价：只要结果落在不同挂载点即 `-EXDEV`。
   若无 VFS（`arkrtos_vfs_mount_count()==0`），视为所有路径都在 `/` 一个挂载内，NO_XDEV 恒成功。
3. **NO_XDEV 不校验目标是否存在**：跨挂载点且目标不存在的路径也回 `-EXDEV`（Linux 在遍历到挂载点时同样回 `-EXDEV`）。
4. **BENEATH 绝对路径判序**：先判 `path[0]=='/'` → `-EXDEV`，再判 dirfd（对齐实测：坏 dirfd + 绝对路径 → `-EXDEV`）；
   空路径 `""` 先于一切 → `-ENOENT`（沿用现有 `lx_path_resolve` 判序）。
5. **IN_ROOT 的绝对路径与 dirfd 判序**：先校验 dirfd → 坏 `-EBADF`、非目录 `-ENOTDIR`（对齐实测），再把绝对路径按根解释。
6. **钳根/越界在组件级判定**：由新解析函数按「基准路径长度 floor」逐组件走，`..` 弹到 floor 以下时
   BENEATH 回 `-EXDEV`、IN_ROOT 钳住（当 `.`）；不做字符串级 `strstr`，也不依赖 `lx_path_normalize` 的「到根为止」。
7. **不跨 syscall**：`openat` / `stat` / `chdir` 等仍用 `lx_path_resolve`（`..` 越过 `/` 钳在 `/`），行为不变。
8. **路径长度**：仍受 `LX_PATH_MAX=64` 字节限制，拼出来越界 `-ENAMETOOLONG`。
9. **`RESOLVE_CACHED` 只是接受**：本层没有缓存未命中失败语义（没有 `-EAGAIN` 分支）。
10. **旧 T2b 断言升级**：`test_linux_abi_host.c` 里「openat2 RESOLVE_NO_XDEV 兑现不了 -EINVAL」
    是当时未实现的表态，本批改为验证 NO_XDEV 真行为（同挂载成功、跨挂载 `-EXDEV`），
    并在 T43 用例里补宿主挂载桩（默认 `/` 与 `/dev`，可配置第二条卷）。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - 常量：`LX_RESOLVE_NO_XDEV(0x01ul)` / `LX_RESOLVE_BENEATH(0x08ul)` / `LX_RESOLVE_IN_ROOT(0x10ul)` /
    `LX_RESOLVE_CACHED(0x20ul)`（在 17779 行 `LX_RESOLVE_NO_MAGICLINKS` 旁）；
  - 新助手：`lx_path_resolve_bounded(base, rel, out, cap, floor_len, beneath)`（组件级、
    带 floor 钳制/越界判定的归一化）、`lx_mount_target_of(path, out)`（借 `arkrtos_vfs_mount_count/info`
    求最深匹配挂载点）、`lx_path_resolve_openat2(dirfd, path, cap, resolve)`（BENEATH/IN_ROOT/普通三分支 +
    NO_XDEV 挂载比较，结果写回 `path`）；
  - `lx_openat2`（17782）：resolve 白名单扩到 5 位 + `BENEATH|IN_ROOT` 同开 `-EINVAL`，
    路径解析由 `lx_dirfd_check` 改为 `lx_path_resolve_openat2`。
- `kernelsrc/tests/test_linux_abi_host.c`：
  - 新增宿主桩 `arkrtos_vfs_mount_count()` / `arkrtos_vfs_mount_info()`（可配置挂载表；
    默认 `{"/", "/dev"}`，另加一条 `/mnt/nor` 卷用于 NO_XDEV 跨挂载）；
  - 更新 T2b 的 NO_XDEV 断言为真实语义；
  - 新增 `t_t43()` 并接入 `main`（全档运行）。

## 2. 判据

### 2.1 正向判据（全部要兑现）

1. **BENEATH 基准内**：dirfd 打开 `/mnt/ram`，`f`、`sub/s`、`sub/../f` 成功且解析成 `/mnt/ram/...`；
   `sub/..` 带 `O_DIRECTORY` 成功；`AT_FDCWD` 相对路径以 cwd 为基准成功。
2. **BENEATH 越界**：`../f` → `-EXDEV`；`./../x` → `-EXDEV`；绝对路径 `/a.txt`、`/` → `-EXDEV`；
   **坏 dirfd(99) + 绝对路径 → `-EXDEV`**（先于 dirfd 校验）；坏 dirfd(99) + 相对路径 → `-EBADF`；
   文件 fd 当 dirfd + 相对路径 → `-ENOTDIR`；空路径 `""` → `-ENOENT`；基准内缺失路径 → `-ENOENT`。
3. **IN_ROOT 钳根**：dirfd 打开 `/mnt/ram`，绝对路径 `/f` 成功解析成 `/mnt/ram/f`（去掉前导 `/` 后从根走）；
   `../f`、`../../f`、`./../f` 均在根处钳住，解析成 `/mnt/ram/f` 成功；`/` 带 `O_DIRECTORY` 成功解析成 `/mnt/ram`；
   相对路径 `f` 成功；`AT_FDCWD` + 绝对 `/x` 按 cwd 为根解释（cwd=`/` → `/x`）；
   **坏 dirfd(99) + 绝对 `/f` → `-EBADF`**；文件 fd 当 dirfd → `-ENOTDIR`；空路径 → `-ENOENT`。
4. **组合与未知位**：`BENEATH|IN_ROOT` 同开 → `-EINVAL`（与 flags 白名单同为 `-EINVAL`，先于路径拷贝）；
   未知 resolve 位 `0x40`、`0x100` → `-EINVAL`；`NO_MAGICLINKS|NO_SYMLINKS` 仍成功；
   `NO_MAGICLINKS|NO_SYMLINKS|BENEATH|IN_ROOT` 中的互斥判定优先。
5. **NO_XDEV**：同挂载（`/` 内路径、`/mnt/ram` 基准内相对路径）成功；跨挂载
   （`AT_FDCWD`(cwd=`/`) 打开绝对 `/dev/x` 或 `/mnt/nor/f`）→ `-EXDEV`；
   dirfd 在 `/mnt/ram` 内打开相对 `../nor/f`（结果落 `/mnt/nor`）→ `-EXDEV`；
   dirfd 在 `/mnt/nor` 打开相对 `f` 成功（起点与结果同在 `/mnt/nor`）；
   BENEATH 的绝对路径仍先回 `-EXDEV`（NO_XDEV 不改变 BENEATH 判序）。
6. **CACHED**：单独 `0x20` 或与任意已支持位组合（`0x20|NO_SYMLINKS`、`0x20|BENEATH`）正常成功，
   不因为「未命中缓存」回 `-EAGAIN`。
7. **既有判序不变**：how 空指针/越界 `-EFAULT`，size<24 `-EINVAL`，size>24 尾部非 0 `-E2BIG`，
   size>24 尾部全 0 成功，flags 未知位 `-EINVAL`，路径空指针 `-EFAULT`，`O_CREAT` 新建走原路径。
8. **挂载桩自检**：宿主桩 `mount_count()` 默认 2（`/` 与 `/dev`），可加 `/mnt/nor` 变 3；
   `mount_info` 越界返回 -1；linux_abi reset 不影响挂载桩。
9. 既有 T2b 中 openat2 相关断言（除 NO_XDEV 那条升级外）全部保持通过；T39–T42 断言全过。

### 2.2 反假绿判据（任一成立即本批不算过）

1. BENEATH 不判绝对路径，或把绝对路径当成相对基准拼（应 `-EXDEV`）。
2. BENEATH 的 `..` 越界被 `lx_path_normalize` 悄悄钳在 `/` 或拼成奇怪路径后仍打开成功。
3. BENEATH 的绝对路径 `-EXDEV` 放在 dirfd 校验之后（坏 dirfd + 绝对路径回 `-EBADF` 而不是 `-EXDEV`）。
4. IN_ROOT 没把绝对路径按根解释（仍解析成系统绝对路径），或 `..` 越过根（结果跑出基准目录）。
5. IN_ROOT 不校验 dirfd（坏 dirfd + 绝对路径回成功或 `-EXDEV`，应 `-EBADF`）。
6. `BENEATH|IN_ROOT` 同时开被当成其中一个处理成功。
7. 未知 resolve 位被悄悄接受（白名单写成了 `& ~known` 反向）。
8. NO_XDEV 恒回 `-EXDEV` 或恒成功（不比较挂载点），或用硬编码 `/dev` 字符串代替挂载表。
9. `RESOLVE_CACHED` 被回 `-EAGAIN` 或 `-EINVAL`。
10. `lx_path_normalize` 被直接改成「全局钳根」而影响 `openat` / `stat` / `chdir` 等既有路径语义。
11. 为迁就实现改既有 T39–T42 断言，或绕过 syscall 入口直接调内部解析函数。
12. QEMU 构建与宿主测试的挂载桩符号不一致（宿主桩缺失导致链接失败，或真实 VFS 里 count 为 0 却假装跨挂载）。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`（openat2 resolve 实义 + 带边界的路径解析 + 挂载点比较）
- `kernelsrc/tests/test_linux_abi_host.c`（挂载桩 + T2b NO_XDEV 断言升级 + `t_t43()` + `main` 接线）
- `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`
- `docs/README.md`、`docs/README.en.md`（T43 文档索引）
- 本文件
