# T45：POSIX AIO 提交期字段校验与访问模式对齐（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T44 只把 `aio_reserved2`/`aio_fildes`/`aio_resfd`/opcode 四条搬到了提交期，
其余 iocb 字段错误（负偏移、iovec 表坏、段数超限、`PWRITE` 只读文件、目录
`PREAD`、`FSYNC` 字段非零）仍记进 `event.res`。本批按 Linux v6.6 `fs/aio.c`
（`aio_read`/`aio_write`/`aio_fsync`/`import_iovec`）的语义把**提交期校验**
补齐对齐，并按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2，
LP64）实测核对判序与边界：

- **宽度/size_t 溢出检查在最前**（先于 fildes/resfd/opcode）：ILP32
  `aio_buf > 0xFFFFFFFF` 或 `aio_nbytes > 0x7FFFFFFF` → `-EINVAL`；LP64
  `aio_nbytes > 0x7FFFFFFFFFFFFFFF` → `-EINVAL`。WSL 实测（LP64）：
  `PREAD nbytes=LLONG_MAX` → 提交 1、完成 `res=8`（memfd 8 字节），
  `LLONG_MAX+1` → 提交期 `-EINVAL`；`aio_buf=0x100000000, n=4` → 提交 1、
  完成 `-EFAULT`（不做 buf 宽度拒绝）。
- **访问模式先判**（`rw_verify_area`/`file_start_write` 的等价）：只读文件
  `PWRITE` 提交期 `-EBADF`；管道写端 `PREAD`/`PREADV` → `-EBADF`，管道写端
  `PWRITE` → 提交成功、完成 `-ESPIPE`；管道写端 `PREAD` 即使
  `aio_offset=-1` 也先回 `-EBADF`（访问模式先于偏移）；目录 `PREAD` → `-EINVAL`、
  目录 `PWRITE` → `-EBADF`（访问模式先于能力）。
- **iovec 提交期导入**（`import_iovec` 等价）：坏表指针 → 提交期 `-EFAULT`；
  `PREADV` + `off=-1` + 坏表 → `-EFAULT`（导入先于偏移）；目录 + 坏表 →
  `-EINVAL`（能力先于导入）；`nb=1025` + 坏表 → `-EINVAL`（段数先于导入）；
  `iov_base` 坏不做提交期校验（完成期 `-EFAULT`）；总长上界按 ABI：
  ILP32 > `0x7FFFFFFF`、LP64 > `0x7FFFFFFFFFFFFFFF` → `-EINVAL`（WSL LP64
  两段各 1G、总 2G → 提交 1、完成 `res=8`，不再按 2G 固定阈值拒绝）。
- **偏移**：`off < 0` → 提交期 `-EINVAL`（`nbytes=0` 也判）；`off + total`
  超 `LLONG_MAX` → `-EINVAL`（WSL：`off=LLONG_MAX-4, n=4` → 提交 1、`res=0`；
  `LLONG_MAX-3, n=4` → `-EINVAL`；`PREADV off=LLONG_MAX-0x3FFFFFFF, len=1G`
  → `-EINVAL`）。
- **`FSYNC`/`FDSYNC`（v6.6 `aio_fsync`）**：`aio_buf`/`aio_offset`/`aio_nbytes`/
  `aio_rw_flags`（offset 12）任一非零 → 提交期 `-EINVAL`；WSL 实测 memfd 干净
  → `res=0`、`rw_flags=1` → `-EINVAL`、目录 → `res=0`、`/dev/null`/管道/
  eventfd → `-EINVAL`、坏 fd 999 + 字段非零 → `-EBADF`（fildes 先于字段）。
- **运行期**：`lx_aio_run` 只留提交期保证不了的错误（`buf=0, n>0` →
  `-EFAULT`；无别名标准流 → `-ESPIPE`）；`aio_nbytes` 与 vectored 总长按
  `LX_AIO_MAX_RW=0x7FFFF000` 钳制（修 T9 `(uint32)n` 截断）。
- 运行期 data 搬运仍是同步、只读卷写仍 `-EROFS`、真实文件 `PREAD` 仍走 VFS；
  不改号表，不动用户 WIP 文件。

WSL 实测补充（探针 `/d/AItools/tmp/aio_probe4.c`，LP64）：`FSYNC /dev/null
O_RDWR` → `-EINVAL`；`FSYNC pipe rd`/`eventfd` → `-EINVAL`；`FSYNC dir`/
`FDSYNC dir` → 提交 1、`res=0`；`FSYNC bad fd(999) + buf/off/nbytes 非零` →
`-EBADF`；`PREADV 2×1G` → 提交 1、`res=8`；`PREADV off=LLONG_MAX-0x3FFFFFFF
len=1G` → `-EINVAL`；`PREAD nbytes=LLONG_MAX` → 提交 1、`res=8`、
`LLONG_MAX+1` → `-EINVAL`。v6.6 内核源码本次未抓到，源码佐证以 v6.6 既有
引用与 WSL 实测为准，如实注明。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| 宽度/size_t 溢出检查 | T9 只在完成期对 `nbytes > 0x7FFFFFFF` 回 `-EINVAL` | **改为提交期，且最前** | ILP32：`buf > 0xFFFFFFFF` 或 `nb > 0x7FFFFFFF` → `-EINVAL`；LP64：`nb > 0x7FFFFFFFFFFFFFFF` → `-EINVAL`；先于 fildes/resfd/opcode（WSL 实测 `nbytes=LLONG_MAX+1` 提交期 `-EINVAL`） |
| 访问模式 | 不检，只读文件 `PWRITE` 完成期 `-EROFS`、管道 `PREAD` 完成期 `-ESPIPE` | **新增提交期 `-EBADF`** | 新助手 `lx_aio_acc_ok(idx, wr)`：控制台本体（F_GETFL=O_RDWR）允许；否则按 `lx_ofd_f()->fl & LX_O_ACCMODE` 判写需 `O_WRONLY|O_RDWR`、读需 `O_RDONLY|O_RDWR`；不符 `-EBADF` |
| 目录能力 | 完成期 `-EISDIR` | **改为提交期 `-EINVAL`（读）** | `LX_FD_DIR` 读操作 → `-EINVAL`；写目录已被访问模式先拒 `-EBADF`（WSL 实测一致） |
| iovec 提交期导入 | 完成期 `lx_aio_run_vec` 逐段读表，失败 `-EFAULT`/`-EINVAL` | **改为提交期** | 新助手 `lx_aio_vec_total()`：`nb > 1024` → `-EINVAL`（段数先于导入）；逐段 `arkrtos_copy_from_user` 读 4/8 字节对，失败 `-EFAULT`；只累加 len 判总长上界（ILP32 `0x7FFFFFFF` / LP64 `0x7FFFFFFFFFFFFFFF`）→ `-EINVAL`；不验 `iov_base`（完成期 `-EFAULT`） |
| 偏移校验 | 完成期 `off < 0 → -EINVAL`；无 `off+total` 溢出检查 | **改为提交期，且加溢出检查** | 判序在 iovec 导入之后：`off < 0` → `-EINVAL`；`off > LLONG_MAX - total` → `-EINVAL` |
| `FSYNC`/`FDSYNC` 字段 | 只看 opcode；`buf/off/nb/rw_flags` 非零也回 `res=0` | **新增提交期校验** | v6.6 `aio_fsync`：`aio_buf || aio_offset || aio_nbytes || aio_rw_flags` 任一非零 → `-EINVAL`；新增 `LX_IOCB_RWFLAGS (12u)`；对象能力仅 `LX_FD_FILE`/`LX_FD_MEMFD`/`LX_FD_DIR`，其余（管道/eventfd/无别名控制台）→ `-EINVAL` |
| 运行期 `lx_aio_run` | 重复做 opcode/off<0/fd=< 等已被提交期保证的检查 | **精简** | 去掉死分支：FSYNC/FDSYNC 直接 `0`；`idx<0`（控制台）→ `-ESPIPE`；vectored → `run_vec`；`nb==0` → `0`；`buf==0` → `-EFAULT`；否则 `lx_aio_rw`；`lx_aio_rw` 删 `LX_FD_DIR → -EISDIR` 分支 |
| 运行期长度钳制 | `lx_aio_rw` 内 `(uint32)n` 截断；`run_vec` 拒 `>0x7FFFFFFF` | **钳到 `LX_AIO_MAX_RW=0x7FFFF000`** | 单段/vectored 总长超过时按 `0x7FFFF000` 截断（Linux `MAX_RW_COUNT` 口径），修 `(uint32)n` 对大 nbytes 的截断（LP64 `LLONG_MAX` → `0x7FFFF000` → memfd 8 字节 → `res=8`） |
| 提交期失败不压事件/不通知 | T44 已保证 | **保持并覆盖新失败路径** | 校验失败 `return (submitted > 0) ? submitted : err`；`#if ARKRTOS_USE_LINUX_SELECT` 下用 eventfd 计数验证 |
| 无别名标准流 0..2 | T44 fildes 活，但 run 里 `lx_fd_find` 会 `-EBADF` | **订正** | 0..2 无别名 = 控制台本体的解析结果 `idx=-1`；FSYNC → 提交期 `-EINVAL`；RW → 提交成功、完成 `-ESPIPE`（控制台本体不支持 AIO 读写） |
| `lx_aio_fd_live` | T44 助手 | **由 `lx_aio_fd_resolve` 取代** | 统一解析 `fildes → idx`（0..2 别名 `lx_std_slot`，无别名 `-1` 控制台；≥3 `lx_fd_find`，失败 `-EBADF`），`precheck` 输出 `idx` 给 `lx_aio_run`，避免重复解析与死分支 |

### 1.2 诚实边界

1. **仍是「提交即同步完成」模型**：没有异步引擎；提交期校验之后立刻搬运数据、
   压事件；错误完成（如 `buf=0 → -EFAULT`、`iov_base` 坏 → `-EFAULT`）仍记进
   `event.res`。与 Linux 一样，这些是「提交被接受、完成带错误」。
2. **不是逐字段的 Linux 源码级复制**：v6.6 内核源码本次未抓到（WSL 无法连
   外网），判序与边界以 WSL 6.18 实测为准；`aio_buf` 宽度的 ILP32 检查无法在
   LP64 WSL 上实测，按 v6.6 `compat_io_submit` 的 32 位宽度语义固化，宿主
   `T_ABI_ILP32` 两档分别断言。
3. **`aio_rw_flags` 仅 FSYNC 校验非零**；读写路径的 `RWF_*` 标志仍忽略不实现
   （T9 既有边界）。
4. **`iovec` 只做导入与总长/段数校验**：不检查 `iov_base` 指针、不在提交期
   预检用户缓冲区可写性（Linux `aio_read`/`aio_write` 的 `access_ok` 在提交
   期，但本层把 `buf=0`/`buf` 坏留完成期 `-EFAULT`，与 T9 一致，这是本层的
   模型边界，不声称与 Linux 的 `access_ok` 时机一致）。
5. **控制台本体（无别名 0..2）**：`FSYNC` 提交期 `-EINVAL`（无对象能力）；
   RW 提交成功、完成 `-ESPIPE`（控制台本体不支持 AIO 读写）；别名指向普通槽则按槽对象处理。
6. **非 `LX_FD_FILE`/`MEMFD`/`DIR` 对象的 `PREAD`/`PWRITE`**：访问模式过了以后
   在完成期回 `-ESPIPE`（管道/eventfd/socket 等），不模拟 Linux 的 `-ESPIPE`
   /`-EINVAL` 按对象细分。
7. **写只读卷仍 `-EROFS`**：`O_RDWR` 打开普通文件（FILEMAP 档）权限过了以后
   写仍在完成期 `-EROFS`；只读打开 `PWRITE` 现在是提交期 `-EBADF`。
8. **目录 `FSYNC` 成功 `res=0`**：不真正刷元数据（本层只读卷无脏页），
   与 WSL 实测（ext4 目录 fsync 成功）同读数、不同内部。
9. **`LX_AIO_MAX_RW` 钳制**：超过 `0x7FFFF000` 的单次/总搬运按 Linux
   `MAX_RW_COUNT` 截断；本层没有把「提交被截断」作为错误回报，按短读语义。
10. **T9/T44 用例订正**：T9 中负偏移、只读文件 `PWRITE`、目录 `PREAD`、iovec
    表坏、单段超 2G（已按 ABI 分支）、段数超 1024 从完成期 `event.res` 改为
    提交期返回（无事件）；T44 判据 9 改以 `g_to_budget=0` 的 memfd `PREAD`
    完成期 `-EFAULT` 为错误完成源（仍验证 RESFD 通知 +1）。文档如实记录是
    **对齐 Linux 的订正**。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - 常量：`LX_IOCB_RWFLAGS (12u)`、`LX_AIO_MAX_RW (0x7FFFF000ull)`；
  - 助手：`lx_aio_fd_resolve(uint32 fd, int32 *p_idx)`（返回 0 或 `-EBADF`；
    `idx=-1` = 控制台本体）、`lx_aio_acc_ok(int32 idx, int32 wr)`（返回 1/0）、
    `lx_aio_vec_total(unsigned long uvec, uint32 cnt, unsigned long long max_total,
    unsigned long long *p_total)`（返回 0 或负 errno）、`lx_aio_precheck(const
    uint8 *iocb, uint16 op, int32 idx)`（返回 0 或负 errno）；
  - `lx_io_submit`：逐条判序 `reserved2` → 宽度/溢出检查 → `lx_aio_fd_resolve`
    → RESFD 解析 → opcode 白名单 → `lx_aio_precheck` → `lx_aio_run(iocb, op,
    idx)` → 压事件 → 通知；
  - `lx_aio_run(const uint8 *iocb, uint16 op, int32 idx)` 精简（见 §1.1）；
  - `lx_aio_rw`：删 `LX_FD_DIR` 分支；memfd/文件 `want` 按 `LX_AIO_MAX_RW`
    钳制；`lx_aio_run_vec`：删 0x7FFFFFFF 拒绝与重复的 iovec 导入校验（导入
    已移到提交期；运行期仍需逐段读表取 base/len，不再做错误分支 dead code
    的重复上界判断），按 `LX_AIO_MAX_RW` 截断总长；删 `lx_aio_fd_live`。
  - AIO 段注释更新。
- `kernelsrc/tests/test_linux_abi_host.c`：
  - 订正 `t_t9` 的 7 处断言（见 §1.2 第 10 条）与 `t_t44` 判据 9；
  - 新增 `t_t45()`（见 §2.1），接入 `main`（在 `t_t44(&c);` 之后）。

## 2. 判据

### 2.1 正向判据（全部要兑现）

1. **宽度检查最前**：ILP32（`T_ABI_ILP32 == 1`）`aio_buf=0x100000000` 或
   `aio_nbytes=0x80000000` → 提交期 `-EINVAL`（无事件）；且坏 fd(99)/
   坏 resfd/坏 opcode 叠加超宽 → 仍 `-EINVAL`（宽度先于 fildes/resfd/opcode）。
   LP64（`T_ABI_ILP32 == 0`）`aio_nbytes=0x8000000000000000` → 提交期
   `-EINVAL`；`aio_nbytes=0x7FFFFFFFFFFFFFFF` → 提交 1、事件 `res=8`；
   `aio_buf=0x100000000, n=4` → 提交 1、事件 `res=-EFAULT`。
2. **访问模式**：只读文件 `PWRITE`/`PWRITEV` → 提交期 `-EBADF`（无事件）；
   管道写端 `PREAD`/`PREADV` → `-EBADF`；管道读端 `PWRITE` → `-EBADF`；管道
   写端 `PWRITE` → 提交 1、事件 `-ESPIPE`；管道写端 `PREAD` + `off=-1` →
   `-EBADF`（访问模式先于偏移）。
3. **目录**：目录 `PREAD`/`PREADV` → 提交期 `-EINVAL`；目录 `PWRITE`/`PWRITEV`
   → 提交期 `-EBADF`；目录 `PREAD` + `off=-1` → `-EINVAL`；目录 `PREADV` +
   坏 iovec 表（`0x1`）→ `-EINVAL`；目录 `PWRITEV` + 坏 iovec 表 → `-EBADF`。
4. **iovec 提交期导入**：坏表指针 → 提交期 `-EFAULT`；坏表 + `off=-1` →
   `-EFAULT`；`nb=1025` + 坏表 → `-EINVAL`；`iov_base=1` + 合法表 → 提交 1、
   事件 `-EFAULT`；`nb=0` → 提交 1、事件 `res=0`；`len=0, base=1` → 提交 1、
   事件 `res=0`；ILP32 单段 `0xFFFFFFFF` 或两段 `0x40000000+0x40000000` →
   提交期 `-EINVAL`；LP64 单段 `0x8000000000000000` → 提交期 `-EINVAL`；
   LP64 两段各 1G → 提交 1、事件 `res=8`。
5. **偏移**：`off=-1`（`nbytes=0` 也判）→ 提交期 `-EINVAL`；`off=LLONG_MAX,
   nbytes=0` → 提交 1、事件 `res=0`；`off=LLONG_MAX, nbytes=1` → 提交期
   `-EINVAL`；`PREADV off=LLONG_MAX-3, len=4` → `-EINVAL`；
   `off=LLONG_MAX-4, len=4` → 提交 1、事件 `res=0`。
6. **FSYNC/FDSYNC**：memfd/目录/只读文件干净字段 → 提交 1、事件 `res=0`；
   `aio_buf`/`aio_offset`/`aio_nbytes`/`aio_rw_flags`(offset 12) 任一非零 →
   提交期 `-EINVAL`；管道读端/写端、无别名标准流 fd 1 → 提交期 `-EINVAL`；
   坏 fd 999 + 字段全非零 → 提交期 `-EBADF`。
7. **运行期**：`buf=0, n=2` → 提交 1、事件 `-EFAULT`；`buf=1, n=0` → 事件
   `0`；无别名标准流 fd 0 `PREAD` → 提交 1、事件 `-ESPIPE`；
   `(ARKRTOS_USE_PAGING_FILEMAP == 1)` 档 `O_RDWR` 文件 `PWRITE` → 提交 1、
   事件 `-EROFS`。
8. **提交期失败无副作用**：`#if (ARKRTOS_USE_LINUX_SELECT == 1)` 下用 eventfd
   验证——提交期失败的 iocb 即使带 `RESFD` 也不压事件、不增加 eventfd 计数
   （`eventfd` 非阻塞读回 `-EAGAIN`，即计数为 0）；随后成功一条计数变 1。
9. **订正后的 T9/T44 断言**：T9 的 7 处断言按 §1.2 第 10 条改提交期返回并
   验证无事件；T44 判据 9 改为 memfd `PREAD` + `g_to_budget=0` → 提交 1、
   eventfd 计数 1、事件 `res=-EFAULT`；其余 T9/T44 断言全部保持通过。
10. **回填**：路线图 §3 标题/§3.2/§4/§7 与 `docs/已知限制.md` 记录八档读数
    与三门禁读数。

### 2.2 反假绿判据（任一成立即本批不算过）

1. 访问模式/目录能力仍记进 `event.res` 而不是提交期返回。
2. 坏 iovec 表记进 `event.res`，或提交期校验 `iov_base`（应留完成期
   `-EFAULT`）。
3. 把非 vectored 的 `aio_buf` 指针校验搬进提交期（应提交成功、完成 `-EFAULT`）。
4. 宽度检查放在 fildes/resfd/opcode 之后（ILP32 超宽 + 坏 fd 应 `-EINVAL`）。
5. iovec 总长仍按 2G 固定阈值拒绝（LP64 两段 2G 应接受，完成 `res=8`）。
6. 运行期仍按 2G 拒绝或 `(uint32)n` 截断使 LP64 大 `nbytes` 读成 0。
7. 目录 `PWRITE` 回 `-EINVAL`/`-EISDIR` 而不是访问模式先判 `-EBADF`。
8. 管道写端 `PREAD` 提交成功、完成 `-ESPIPE` 而不是提交期 `-EBADF`。
9. `FSYNC` 字段校验未做，或放在 fildes 之前（坏 fd + 字段非零应 `-EBADF`）。
10. 提交期失败仍压事件或增加 eventfd 计数（用事件数/eventfd 双验证发现）。
11. 为迁就实现改 T9/T44 以外的既有断言，或绕过 syscall 直接调内部函数。
12. 只测 `io_submit` 返回值不读事件/eventfd 计数（数字对不上）。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`（提交期字段校验与访问模式对齐 + 运行期钳制）
- `kernelsrc/tests/test_linux_abi_host.c`（T9/T44 断言订正 + `t_t45()` + `main` 接线）
- `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`
- `docs/README.md`、`docs/README.en.md`（T45 文档索引）
- 本文件
