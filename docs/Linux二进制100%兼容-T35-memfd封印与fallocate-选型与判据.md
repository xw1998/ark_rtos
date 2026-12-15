# T35：memfd 封印（F_ADD_SEALS/F_GET_SEALS）与 memfd 的 fallocate（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

`memfd_create` 早就有了（`LX_FD_MEMFD`，固定 4096B×2），但它的两件招牌语义一直缺：
① `fcntl(F_ADD_SEALS/F_GET_SEALS)` 现在落在 default 回 `-EINVAL`，既设不了封印也读不到
默认封印；② `fallocate` 现在对所有 fd 一视同仁回 `-EROFS`，对 memfd 是错的（memfd 本来就在
内存里，能分配/打洞）。本批照 Linux `mm/memfd.c` 的 `memfd_add_seals()`/`memfd_get_seals()` 判序
接上 `F_ADD_SEALS`(1033)/`F_GET_SEALS`(1034)，让 `F_SEAL_SEAL/SHRINK/GROW/WRITE/FUTURE_WRITE/EXEC`
在 `write`/`pwrite`/`ftruncate`/`fallocate`（以及以 memfd 为目标的 `splice`/`sendfile`）上真正执法，
并给 memfd 接上 `fallocate` 的三种合法用法（`mode 0`、`FALLOC_FL_KEEP_SIZE`、
`FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE`）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（判据永远是 §2 那些条，这张表只排期）

| 候选 | 现状 | 本批判定 | 理由（对着内核源码） |
|------|------|---------|----------------------|
| `fcntl(F_ADD_SEALS)`（1033）/`fcntl(F_GET_SEALS)`（1034） | `lx_fcntl` `default` → `-EINVAL` | **改（受限真实现）** | `mm/memfd.c` `memfd_add_seals()`：① `if (!(file->f_mode & FMODE_WRITE)) return -EPERM;`（**先于**未知位检查）② `if (seals & ~F_ALL_SEALS) return -EINVAL;`（`F_ALL_SEALS=0x3f`）③ `memfd_file_seals_ptr()` 为空（非 memfd 文件）→ `-EINVAL` ④ `*seals & F_SEAL_SEAL` → `-EPERM` ⑤ 加 `F_SEAL_WRITE` 时要 `mapping_deny_writable`/`memfd_wait_for_pins`，失败 `-EBUSY`（本层 memfd 不可 mmap，不可达）⑥ 加 `F_SEAL_EXEC` 且 inode 有执行位 → 隐式并上 `SHRINK\|GROW\|WRITE\|FUTURE_WRITE` ⑦ `*seals |= seals; return 0`。`memfd_get_seals()` 非 memfd → `-EINVAL`，否则回当前位图（**不要求写模式**） |
| 默认封印位 | `lx_memfd_t` 只有 `used/refs/size/buf` | **改（随批补齐）** | `memfd_alloc_file()`：不带 `MFD_ALLOW_SEALING` 时初始 `seals` 即 `F_SEAL_SEAL`（`F_GET_SEALS` 回 1，之后 `F_ADD_SEALS` 一律 `-EPERM`）；带 `MFD_ALLOW_SEALING` 时清掉 `F_SEAL_SEAL`（初始 0）。`lx_memfd_create` 现在**没有记录** `ALLOW_SEALING`，要记进对象 |
| `write`/`pwrite` 对 memfd 的封印执法 | `lx_memfd_write_at` 无封印检查 | **改（受限真实现）** | shmem 写入路径：`F_SEAL_WRITE`/`F_SEAL_FUTURE_WRITE` → 任何非零字节 `write`/`pwrite` 一律 `-EPERM`（`write(0)` 仍 0，零字节不碰文件）；`F_SEAL_GROW` → 只在 `pos + len > size` 时 `-EPERM`（原地覆盖允许）。`writev`/`pwritev`/AIO/io_uring 在 `arkrtos_linux_abi.c` 里都汇入 `lx_memfd_write_at`，一处执法全覆盖 |
| `ftruncate` 对 memfd 的封印执法 | `lx_ftruncate` memfd 分支只判 `O_RDONLY`→`-EINVAL` 和 4096 上限 | **改（受限真实现）** | shmem `setattr` 路径：缩小且 `F_SEAL_SHRINK` → `-EPERM`；增大且 `F_SEAL_GROW` → `-EPERM`；等长 → 允许（0）。判序：`O_RDONLY`→`-EINVAL`（既有）→ 封印 `-EPERM` → 4096 容量 `-EINVAL`（封印先于本层容量上限，与内核「封印拒绝写在 fs 拒绝之前」同理） |
| `fallocate` 对 memfd | `lx_fallocate` 对所有 fd 一律 `-EROFS` | **改（受限真实现）** | `mm/shmem.c` `shmem_fallocate()`：模式白名单只有 `KEEP_SIZE(0x01)`/`PUNCH_HOLE(0x02)`，其它位 → `-EOPNOTSUPP`（**比既有 0x3B 白名单更严**：ZERO_RANGE/COLLAPSE_RANGE/INSERT_RANGE 对 tmpfs 不支持 → `-EOPNOTSUPP`）；`PUNCH_HOLE` 不带 `KEEP_SIZE` → `-EOPNOTSUPP`；`off<0 \|\| len<=0` → `-EINVAL`；封印：`PUNCH_HOLE` 且 `WRITE\|FUTURE_WRITE` → `-EPERM`，不带 `KEEP_SIZE` 且 `off+len>size` 且 `GROW` → `-EPERM`；非 memfd fd 仍走既有 `-EROFS`（不改旧断言） |
| 以 memfd 为目标的 `splice`/`sendfile`（`copy_file_range`） | 约 5700 / 27300 行**直接写 `s_memfd[].buf`**，绕过 `lx_memfd_write_at` | **改（随批纳入执法）** | 内核里 splice/sendfile 写文件同样走 `->write_iter` → shmem 封印检查；不补这条会在「只封 write、splice 照样改内容」处留洞。在搬第一块之前按 `WRITE\|FUTURE_WRITE`、`GROW && off+len>size` 判，命中 `-EPERM` 且不搬字节、不消费源 |
| `dup`/`fork` 后的封印共享 | `dup` 共用同一 `lx_memfd_t`（引用计数） | **随现有对象模型天然成立** | 封印是 file/inode 属性，内核里 dup 共享同一 `file`；本层 `lx_fd_dup` 复制 `pipe` 索引，天然共享 `s_memfd[oi].seals`；关掉一个 fd 另一 fd 仍见封印 |
| `MFD_NOEXEC_SEAL`(0x08)/`MFD_EXEC`(0x10) | flags 白名单只收 `CLOEXEC\|ALLOW_SEALING`，其余 `-EINVAL` | **不做** | 本层 memfd 没有 inode 权限位、没有 `mmap` 执行语义；收下 `MFD_NOEXEC_SEAL` 只是假装设了「不可执行」，不如如实拒绝。写入边界 |
| `F_ADD_SEALS(F_SEAL_WRITE)` 的 `-EBUSY`（有可写映射） | memfd 不支持 `mmap`（`lx_mmap_file` 对 `LX_FD_MEMFD` 回 `-EBADF`） | **不做（不可达）** | 没有共享可写映射就没有 pin；本层无法制造 `-EBUSY` 场景，如实写边界 |
| `memfd_secret` 上的 `F_ADD_SEALS`/`F_GET_SEALS` | T26 口径：secretmem 无 seal（`F_ADD_SEALS` → `-EINVAL`） | **补成判序一致** | 新 `lx_fcntl` 分支对非 memfd 走同一判序：secretmem 可写 `F_ADD_SEALS(合法位)` → 走到「非 memfd」`-EINVAL`（与 T26 文档口径一致）；`F_GET_SEALS` → `-EINVAL` |
| `MFD_HUGETLB`(0x04)/`MFD_HUGE_*`、`fallocate` 的 ZERO_RANGE/COLLAPSE/INSERT | 未做 | **不做** | 无大页/无块对齐文件系统语义；如实 `-EINVAL`（flags）/`-EOPNOTSUPP`（fallocate 模式） |
| 表态表 `s_lx_unsup[]` 25 条、其它已冻结批次 | — | **不动** | T30 已逐条核过 |

### 1.2 诚实边界（先说清楚不做什么）

1. **memfd 不支持 `mmap`**（`lx_mmap_file` 只接 `LX_FD_FILE`，对 `LX_FD_MEMFD` 回 `-EBADF`），所以 `F_SEAL_WRITE` 的 `-EBUSY`（已有可写共享映射）分支在本层**不可达**，不伪造。
2. **`F_SEAL_EXEC` 的隐式位**：本层 memfd 没有 inode mode/chmod，按「memfd 默认 0777 有执行位」处理，因此加 `F_SEAL_EXEC` **总是**并上 `SHRINK|GROW|WRITE|FUTURE_WRITE`（与内核「inode 有 0111 时隐式加这四位」一致）；不提供「先 chmod 去执行位再加 F_SEAL_EXEC 只置 32」这条路。
3. **容量固定 `LX_MEMFD_BYTES=4096`、对象池 `LX_MEMFD_MAX=2`**：`fallocate` 增长请求若 `off+len > 4096` → `-ENOSPC`（本层物理容量只有 4KB，不假装能长）；`ftruncate` 超 4096 仍 `-EINVAL`（既有口径）。`PUNCH_HOLE` 不受该上限约束（超出 size 的部分本就是空洞，直接 0 成功）。
4. **`PUNCH_HOLE` 按字节清零，不按页对齐**：内核 tmpfs 打洞按页（`PAGE_SIZE` 对齐），本层缓冲区是字节数组，按 `[off, min(off+len, size))` 真清零；`off >= size` 时 `-no-op` 回 0（同内核）。不要求 offset/len 页对齐。
5. **`fallocate(mode 0)` 的语义**：在 `size` 内是空操作（本层没有「未分配的块」概念，缓冲区恒在）；超出 `size` 时把 `[size, off+len)` 清零（本就是 0）并把 `size` 抬到 `off+len`；`FALLOC_FL_KEEP_SIZE` 时分配但不改 `size`。`F_SEAL_WRITE/FUTURE_WRITE` 只拦 `PUNCH_HOLE`（与 man `F_SEAL_WRITE`「写/打洞失败」一致），`mode 0` 分配/扩展只受 `F_SEAL_GROW` 管；这是本层口径。
6. **写路径封印判序**（冻结，机械可判）：`lx_memfd_write_at` 依次：oi 失效 `-EBADF` → `want==0` 回 0（**不查封印**）→ 封印检查（`WRITE|FUTURE_WRITE` 或 `GROW && pos+want > size` → `-EPERM`）→ `ua==0` `-EFAULT` → `pos>=4096` `-ENOSPC` → 截到容量 `n` → 拷贝。即封印错误**先于** EFAULT/ENOSPC；`F_SEAL_GROW` 的判定按**请求长度 `want`**（`pos+want > size` 整笔拒绝，不做部分写入）。现有未加封印的用例不受影响（seals==0 时各步行为与 T3 原样）。
7. **`splice`/`sendfile`/`copy_file_range` 写 memfd 的执法点**：在搬运循环之前按目标 memfd 的 `seals` 与起始 `off`、总 `len` 判一次（`WRITE|FUTURE_WRITE` → `-EPERM`；`GROW && off+len > size` → `-EPERM`），命中就**一个字节都不搬、源管道/文件不消费**；不命中则循环里沿用既有的截断/短传规则（与未封前一致）。
8. **`F_ADD_SEALS` 的写模式判定**：本层用 `s_fd[idx].fl & LX_O_ACCMODE != LX_O_RDONLY` 近似内核 `FMODE_WRITE`；标准流槽（`idx<0` 的控制台）按可写处理（`F_GETFL` 回 `O_RDWR`），所以对它 `F_ADD_SEALS` 会走到「非 memfd」`-EINVAL`。memfd 由 `memfd_create` 以 `O_RDWR` 装 fd，无法造出只读 memfd；只读分支用管道读端（`O_RDONLY`）验。
9. **`F_SEAL_SEAL` 拦的是 `F_ADD_SEALS`，不拦 `F_GET_SEALS`/读/已有封印执法**；一旦置 `F_SEAL_SEAL` 之后所有 `F_ADD_SEALS`（含 `0`）都 `-EPERM`（同内核 ④ 在 ⑦ 之前）。
10. **`F_ADD_SEALS(0)`**：判序过完（写模式、未知位、memfd、SEAL_SEAL）后 `seals |= 0`，回 0 不改位图（同内核）。
11. **`fallocate` 的 mode 白名单按 fd 种类分**：memfd 用严格白名单 `KEEP_SIZE|PUNCH_HOLE`（0x08/0x10/0x20 → `-EOPNOTSUPP`），非 memfd 保持既有 0x3B 白名单后 `-EROFS`（不破旧断言）。`PUNCH_HOLE` 不带 `KEEP_SIZE` 两者都 `-EOPNOTSUPP`（既有行为）。
12. **fallocate 容量/封印判序**：memfd 上依次 `off<0||len<=0` → `-EINVAL` → 封印检查 → `-EPERM` → 容量检查（非 PUNCH 且 `off+len>4096`）→ `-ENOSPC` → 执行。
13. **`memfd_secret` 不参与**：其 fd 种类是 `LX_FD_SECMEM`，`F_GET_SEALS`/`F_ADD_SEALS` 走「非 memfd」分支（`-EINVAL`，只读时先 `-EPERM`），T26 的 `ftruncate`/`mmap`/读写拒绝语义不变。
14. **无多进程共享 fd**：本层一个进程槽，seals 是 `lx_memfd_t` 对象属性，`dup` 共享；`arkrtos_linux_abi_reset` 清对象池时封印一并丢弃（与 memfd 内容同口径）。

### 1.3 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - 常量：`LX_MFD_CLOEXEC`/`LX_MFD_ALLOW_SEALING` ~1191-1192（新加 `LX_F_ADD_SEALS 1033`、`LX_F_GET_SEALS 1034`、`LX_F_SEAL_SEAL 1`/`SHRINK 2`/`GROW 4`/`WRITE 8`/`FUTURE_WRITE 16`/`EXEC 32`、`LX_F_ALL_SEALS 0x3f`）；`LX_F_*` 常量区 ~1458-1475。
  - `lx_memfd_t` ~2179-2188（新加 `uint32 seals;`）；`s_memfd[LX_MEMFD_MAX]` ~2222。
  - `lx_memfd_size` 2630、`lx_memfd_read_at` 2641、`lx_memfd_write_at` 2689（新加封印检查）；`lx_memfd_create` 22715（按 `ALLOW_SEALING` 初始化 `seals`）。
  - `lx_fcntl` 7169（switch 里加 `LX_F_ADD_SEALS`/`LX_F_GET_SEALS` 两个 case，落到新函数 `lx_memfd_add_seals`/`lx_memfd_get_seals`）。
  - `lx_ftruncate` 13803（memfd 分支 13819 加 SHRINK/GROW 检查）。
  - `lx_fallocate` 16685（memfd 分支新做；非 memfd 仍 `-EROFS`）。
  - `splice` 写 memfd 目标 ~5699（`lx_splice`）、`sendfile`/`copy_file_range` 写 memfd 目标 ~27273（函数名以源码为准，起批时再核对入口行号）。
  - 分发：`lx_fcntl` 33604、`lx_ftruncate` 33689、`lx_fallocate` 34327、`lx_memfd_create` 34416。
  - `lx_mmap_file` 17378（`kind != LX_FD_FILE` → `-LX_EBADF`，memfd 不可映射，本批不动）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t34()` 在 main 里接在 `t_t33` 后（起批时在 `t_t34(&c);` 后接 `t_t35(&c);` 并定义 `t_t35()`）；`LX_MAX_FD=8`；memfd 用例不依赖 socket 服务，全部放默认档。
- 判据文档：`docs/Linux二进制100%兼容-口径与路线图.md` §3 标题/读数、§3.2 内核子对象（memfd 行）与新增 T35 行、§4 追加 T35 里程碑行、§7 百分比。

## 2. 判据（起批前冻结，逐条机械可判）

### 2.1 正向判据

1. **宿主用例全绿**：`test_linux_abi_host` 新档 `t_t35()` 内所有断言通过；旧断言原样通过；四档（default/socket/64/fork）checks 数只增不减、0 failed。
2. **默认封印状态**：`memfd_create(name, 0)` → `fcntl(fd, F_GET_SEALS)` 回 `1`（`F_SEAL_SEAL`）；`memfd_create(name, MFD_ALLOW_SEALING)` → `F_GET_SEALS` 回 `0`。
3. **`F_GET_SEALS` 判序**：不存在的 fd → `-EBADF`；管道读端/写端、`memfd_secret` fd → `-EINVAL`；未知 fcntl cmd（如 `1035`）→ `-EINVAL`（既有 default）；memfd 读端/写端（含 `dup` 出来的）读回同一值。
4. **`F_ADD_SEALS` 判序**：① 不存在 fd → `-EBADF`；② 只读 fd（管道读端）带未知位 `0x40` → `-EPERM`（写模式检查先于未知位）；③ memfd(ALLOW_SEALING) 加 `0x40` → `-EINVAL` 且 `F_GET_SEALS` 仍 0；④ 管道写端（可写非 memfd）加合法位 `F_SEAL_SEAL` → `-EINVAL`；⑤ 无 `ALLOW_SEALING` 的 memfd 加 `F_SEAL_SEAL` → `-EPERM`；⑥ memfd(ALLOW_SEALING) 加 `0` → 0 且 seals 仍 0；⑦ 加 `F_SEAL_SHRINK` → 0 且 `F_GET_SEALS` 含 2；再加 `F_SEAL_GROW` → 0 且含 6（累积）；⑧ 加 `F_SEAL_SEAL` → 0 且 `F_GET_SEALS==0x3f`；之后 `F_ADD_SEALS(0)`/`F_ADD_SEALS(F_SEAL_WRITE)` → `-EPERM`。
5. **`F_SEAL_WRITE` 执法**：memfd(ALLOW_SEALING) 先 `write("ABC",3)`；加 `F_SEAL_WRITE`；随后 `write(fd,"x",1)` → `-EPERM`、`pwrite(fd,"x",1,0)` → `-EPERM`、`pwrite(fd,"x",1,3)` → `-EPERM`、`write(fd,"x",0)` → 0；`read`/`pread` 仍正常回 `"ABC"`；size 仍 3、内容未变。
6. **`F_SEAL_FUTURE_WRITE` 执法**：同上流程改加 `F_SEAL_FUTURE_WRITE`(16)：`write`/`pwrite` → `-EPERM`，读正常。
7. **封印先于 EFAULT**：`F_SEAL_WRITE` 后 `write(fd, NULL, 3)` → `-EPERM`（不是 `-EFAULT`）。
8. **`F_SEAL_GROW` 执法**：memfd(ALLOW_SEALING) `write("AB",2)`，加 `F_SEAL_GROW`(4)：① `write(fd,"C",1)`（off=2，2+1>2）→ `-EPERM`，size 仍 2；② `pwrite(fd,"CD",2,0)`（0+2<=2）→ 2 且内容 `"CD"`；③ `pwrite(fd,"XY",2,1)`（1+2>2）→ `-EPERM` 且内容/size 不变（不部分写）；④ `ftruncate(fd,3)` → `-EPERM`；⑤ `ftruncate(fd,2)`（等长）→ 0；⑥ 无 SHRINK 时 `ftruncate(fd,1)` → 0，size=1。
9. **`F_SEAL_SHRINK` 执法**：memfd(ALLOW_SEALING)，`ftruncate(fd,10)`；加 `F_SEAL_SHRINK`(2)：`ftruncate(fd,5)` → `-EPERM`、size 仍 10；`ftruncate(fd,10)` → 0；无 GROW 时 `ftruncate(fd,20)` → 0 且 size=20、新字节读为 0；再加 `F_SEAL_GROW` 后 `ftruncate(fd,15)`/`ftruncate(fd,25)` 都 `-EPERM`，`ftruncate(fd,20)` → 0。
10. **`ftruncate` 判序**：只读 fd → `-EINVAL`（既有）；sealed `F_SEAL_GROW` 的 size=2 memfd 上 `ftruncate(fd,5000)` → `-EPERM`（封印先于 4096 容量 `-EINVAL`）；未封印 memfd `ftruncate(fd,5000)` → `-EINVAL`（既有口径不变）。
11. **`F_SEAL_EXEC`**：memfd(ALLOW_SEALING) 加 `F_SEAL_EXEC`(32) → 0，`F_GET_SEALS` 回 `0x3e`（32|2|4|8|16，隐式加四位）；之后 `ftruncate(fd,0)` → `-EPERM`、`write` → `-EPERM`；再加 `F_SEAL_SEAL` → 0，`F_GET_SEALS==0x3f`。
12. **封印刷新在 `dup` 间共享**：`memfd_create(ALLOW_SEALING)` → `f1`；`dup(f1)` → `f2`；`F_ADD_SEALS(f1, F_SEAL_WRITE)` 后 `F_GET_SEALS(f2)` 含 8、`write(f2,...)` → `-EPERM`；`F_ADD_SEALS(f2, F_SEAL_SHRINK)` 后 `F_GET_SEALS(f1)` 含 8|2；`close(f1)` 后 `f2` 上封印仍在。
13. **`fallocate` 对 memfd 的模式判序**：mode `0x08`/`0x10`/`0x20`/`0x04` → `-EOPNOTSUPP`；`mode=0x02`（PUNCH 不带 KEEP_SIZE）→ `-EOPNOTSUPP`；`mode=0, off=-1`/`len=0`/`len=-1` → `-EINVAL`；管道写端 `fallocate(mode=0,0,1)` → 仍 `-EROFS`（非 memfd 不变）。
14. **`fallocate` 对 memfd 的真实语义**：① 初始 `size=0`，`fallocate(fd,0,0,8)` → 0、`lseek(fd,0,SEEK_END)==8`、读回 8 个 0；② `pwrite("01234567",8,0)` 后 `fallocate(fd,KEEP_SIZE|PUNCH_HOLE,2,3)` → 0，size 仍 8，内容 `01\0\0\0 567`；③ `PUNCH_HOLE` 超出 size（size=8，punch off=10 len=4）→ 0、size/内容不变；④ size=2 时 `fallocate(fd,0,4,4)` → 0、size=8、`[0,2)` 原内容保留、`[2,8)` 为 0；⑤ `fallocate(fd,KEEP_SIZE,4,4)` → 0、size 不变；⑥ 容量：`fallocate(fd,0,4090,100)`（off+len=4190）→ `-ENOSPC` 且 size 不变；`fallocate(fd,0,0,4096)` → 0、size=4096；再 `fallocate(fd,0,0,4096)` → 0；⑦ `PUNCH_HOLE` 不撞容量：`fallocate(fd,KEEP_SIZE|PUNCH_HOLE,5000,10)` → 0。
15. **`fallocate` × 封印**：① 加 `F_SEAL_GROW` 后 size=2：`fallocate(fd,0,2,2)` → `-EPERM` 且 size 仍 2；`fallocate(fd,0,0,2)` → 0；`fallocate(fd,KEEP_SIZE,2,2)` → 0 且 size 仍 2（KEEP_SIZE 不改 size，不受 GROW 拦）；② 加 `F_SEAL_WRITE`（或 `FUTURE_WRITE`）后 `fallocate(fd,KEEP_SIZE|PUNCH_HOLE,0,4)` → `-EPERM` 且内容不变；`fallocate(fd,0,0,size)` 仍 0（mode 0 不碰内容）；③ 封印先于容量：`F_SEAL_GROW` 且 `fallocate(fd,0,4090,100)` → `-EPERM`（不是 `-ENOSPC`）。
16. **`splice`/`sendfile` 写 memfd 的封印执法**：`memfd(ALLOW_SEALING)`、加 `F_SEAL_WRITE`；管道写端有数据 `splice(pipe_r, NULL, memfd_fd, NULL, 4, 0)` → `-EPERM`，memfd size/内容不变，管道数据仍在（`read` 还能读回）；`sendfile(memfd_fd, pipe_r, NULL, 4)` → `-EPERM`（或对应函数既有返回约定，起批时按 `lx_sendfile` 实际签名断言同为 `-EPERM`）且源不被消费；加 `F_SEAL_GROW` 且 `off+len>size` 的 splice/sendfile → `-EPERM`；未加封印时既有 splice/sendfile memfd 话题的行为不变。
17. **覆盖率**：`coverage_gate.py` 的 `arkrtos_linux_abi` 并集 **≥ 97.60（基线只许上提，禁止 `--update`）**。
18. **子门禁**：`linux_abi_gate` 14 passed；`warn_gate` 零告警；全量 `ci_gate --jobs 1` **142 passed / 1 failed(api-doc 用户 WIP 如实留红) / 0 skipped**；`icount-stack` 判据行读数不劣化、`-icount` 档零 FATAL。

### 2.2 反假绿（坏样本必须被判红）

1. `F_GET_SEALS` 对所有 fd 都回 0 而不分 memfd/非 memfd：判据 3 中管道/secretmem 应 `-EINVAL` 却回 0，红。
2. `F_ADD_SEALS` 不按内核判序（先查未知位再查写模式、或忘查 `F_SEAL_SEAL`）：判据 4 的 ②（读端+未知位应 `-EPERM`）或 ⑤/⑧（已有 SEAL_SEAL 仍可加）红。
3. 无 `ALLOW_SEALING` 也允许加封印，或带 `ALLOW_SEALING` 仍初始 `F_SEAL_SEAL`：判据 2/4 红。
4. `F_SEAL_WRITE`/`FUTURE_WRITE` 不拦写（只记位图不执法）：判据 5/6 红。
5. `F_SEAL_GROW` 把原地覆盖也拒了，或允许越界增长，或部分写入：判据 8 的 ②/①/③ 红。
6. `F_SEAL_SHRINK` 只拦 ftruncate 变小但漏了等长/增长放行：判据 9 红。
7. `F_SEAL_EXEC` 只记 32 不隐式并位：判据 11 `F_GET_SEALS` 回 32 而不是 `0x3e`，红。
8. `fallocate` 对 memfd 仍 `-EROFS` 或照搬 0x3B 白名单把 0x10 送回 `-EROFS`：判据 13/14 红。
9. `PUNCH_HOLE` 不清零/会改 size，或 `fallocate` 增长不抬 size：判据 14 红。
10. `splice` 仍直接写 `s_memfd[].buf` 绕开封印：判据 16 红。
11. 封印记在 fd 槽上而不是 memfd 对象上，`dup` 后不共享：判据 12 红。
