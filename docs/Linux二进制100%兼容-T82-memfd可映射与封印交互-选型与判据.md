# T82：memfd 可映射与封印交互（选型与判据，起批前冻结）

日期：2026-12-18　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按路线图 §3.2「memfd 不可 mmap」这条诚实边界，在文件映射档（`ARKRTOS_USE_PAGING_FILEMAP=1`）给 `memfd` 补上真映射：**MAP_PRIVATE 快照**、**MAP_SHARED 共享映射与对象的一致性**（`write`/`pwrite`/`ftruncate`/`fallocate`/`sendfile`/`splice` 与共享映射窗口双向同步）、**`msync`/`munmap` 写回**，以及 **`F_SEAL_WRITE` 在存在共享映射时按 Linux 回 `-EBUSY`**（`F_SEAL_FUTURE_WRITE` 不加此限制）。语义依据为 WSL2 Ubuntu 24.04（6.18.58.1-microsoft-standard-WSL2）探针实测 + Linux `mm/memfd.c`/`mm/shmem.c` 行为复核；硬做不了的（非 FILEMAP 档、私有映射跟随更新、多段共享映射同一物理页）继续如实列边界。

## 1. 选型

### 1.1 逐条选型依据（WSL 6.18 探针实测 + Linux 源码复核）

- WSL 探针（`memfd_create(MFD_ALLOW_SEALING)` + `ftruncate(4096)` + `mmap`）实测读数：
  - `MAP_SHARED` 可写映射把首字节改成 `Z` 后 `read(2)` 读到 `Zbcd`；随后 `pwrite(0,"QQ")`，映射窗口读到 `QQcd`；再在窗口写 `RR`，`pread(0,8)` 读到 `QQcdRR`——**共享映射与 read/write 双向立即可见**。
  - 存在可写 `MAP_SHARED` 映射时 `fcntl(F_ADD_SEALS, F_SEAL_WRITE)` → `-1 / EBUSY`；先加 `F_SEAL_FUTURE_WRITE` → 0（允许）；`munmap` 之后再加 `F_SEAL_WRITE` → 0。
  - `MAP_PRIVATE` 可写映射：文件在映射后被 `pwrite(0,"WXYZ")` 改写，**尚未写过的那一页**窗口读到 `WXYZ`；窗口自己写过 `P` 之后 `pwrite(0,"1234")`，窗口首字节仍是 `P`（COW），文件读到 `1234`。
  - 仅存在**只读** `MAP_SHARED` 映射（fd 以读写语义持有）时 `F_ADD_SEALS(F_SEAL_WRITE)` 同样 `-EBUSY`——内核 `mapping_deny_writable` 看 `i_mmap_writable`，映射带 `VM_SHARED|VM_MAYWRITE` 即计入；而 `MAP_PRIVATE` 映射不拦（`F_SEAL_WRITE` → 0）。
- Linux 判序（`mm/memfd.c` `memfd_add_seals`）：`F_SEAL_SEAL` 已置 → `-EPERM`；再对 `F_SEAL_WRITE` 调 `mapping_deny_writable` 失败 → `-EBUSY`；`F_SEAL_FUTURE_WRITE` 不要求无映射。本层沿用 T35 既有封印判序，只在 `F_SEAL_SEAL` 检查之后、置位之前插入 `F_SEAL_WRITE` 的映射冲突检查。
- 映射语义：`mmap(memfd, MAP_SHARED)` 进 `s_fmap[]` 记账（新增 `is_memfd`/`midx`/`writable` 三格，`LX_FILEMAP_MAX=2` 不变）；每次碰 `s_memfd[oi].buf` 的入口先做「可写共享映射 → buffer」冲刷、改完 buffer 再做「buffer → 全部共享映射窗口」回装，保证同进程内 `read`/`write`/`ftruncate`/`fallocate`/`msync`/`munmap` 与共享映射看到的是同一份内容。`mmap(memfd, MAP_PRIVATE)` 是 mmap 时刻的快照，不记账。

### 1.2 诚实边界

1. **只在文件映射档（`ARKRTOS_USE_PAGING_FILEMAP=1`，宿主 combo 档）生效**：其余档 memfd 仍走既有的「非匿名映射回 `-ENOSYS`」路径，不偷偷降级为私有映射。
2. **私有映射是 mmap 时刻快照**：Linux 私有映射在未写页上能看到之后 `write()` 的更新；本层不跟踪私有映射，不刷新（探针第 3 条的「未写页见更新」这一半不兑现，已写页 COW 语义一致）。
3. **多段共享映射不是同一物理页**：两段 `MAP_SHARED` 映射各是堆窗口里一份拷贝，flush 时按 fmap 槽顺序把窗口内容收进对象，重叠区后收者覆盖；不发生「两段映射同时看到对方未 flush 的字节」，各系统调用入口会先冲后装所以跨调用可见。每进程记账槽仍为 2（`LX_FILEMAP_MAX`），共享映射与文件映射共用。
4. **容量与长度**：memfd 对象容量仍为 `LX_MEMFD_BYTES=4096`；`mmap` 的 `len` 超过 4096 如实 `-ENOMEM`（Linux 可以映射更大、越界页 SIGBUS；本层不假装有第二页）。`offset` 必须 4096 对齐，与文件映射同一条判序。
5. **越 EOF 的写入不撑长对象**：共享映射 flush 只收 `[off, min(off+len, size))`；Linux 在越 EOF 页上访问会 SIGBUS，本层不主动投 SIGBUS（沿用文件映射边界），只保证不把文件莫名撑长。
6. **映射使对象存活**：共享映射给 `s_memfd[oi].maprefs` 记引用，最后一个 fd 关闭后对象仍保留到 `munmap`/进程槽重置；私有映射不记引用（内容已快照，对象可回收）。
7. **`MAP_FIXED + 共享 memfd`** 仍 `-ENOSYS`（与 `MAP_FIXED + 共享文件映射` 同口径）；`MAP_FIXED + 私有 memfd` 与文件映射一样走同一地址装载。
8. **不投 SIGBUS/SIGSEGV**：越窗口、越 EOF 的访问由复制接口的 `-EFAULT` 体现，不伪造信号帧。
9. **`splice`/`sendfile` 的 memfd 端**：入口与出口按同一组 flush/reload 与对象同步；沿用既有 `LX_IO_CHUNK` 搬运（非零拷贝）。
10. **`F_SEAL_EXEC` 对已映射对象**：本层不拦截 `execve` 之外的 path 语义；`F_SEAL_WRITE` 仅按「存在任意共享映射 → `-EBUSY`」判定，与 WSL 探针一致（整页粒度）。

## 2. 判据（正向 + 反假绿）

1. **mmap 前置判序**：`memfd` 非匿名映射在文件映射档不再 `-EBADF`/`-ENOSYS`；`prot` 不含 `PROT_READ` → `-EINVAL`；`offset` 非 4096 对齐 → `-EINVAL`；`len==0` 仍 `-EINVAL`；`PRIVATE|SHARED` 同时给仍 `-ENOSYS`；`len > LX_MEMFD_BYTES` → `-ENOMEM`；坏 fd / 非 memfd 非文件 → `-EBADF`（保持既有）。
2. **MAP_PRIVATE 快照**：写满 memfd 后私有映射首段内容等于对象内容、EOF 之后清零；装载后对象再被 `write`/`ftruncate` 增长，私有窗口不刷新；私有映射在窗口改字节后不影响对象、不产生写回记账（`msync` 回 0 且 `s_fmem` 内容不变）；`MAP_FIXED + 私有` 能装载到指定页对齐地址。
3. **MAP_SHARED 双向一致**：`mmap(SHARED, PROT_READ|PROT_WRITE)` 后：窗口改字节 → 同 fd `read`/`pread` 见新值；`pwrite` 改 → 窗口见新值；`ftruncate` 缩短后窗口截止新 size，增长后窗口见清零；`fallocate(PUNCH_HOLE|KEEP_SIZE)` 清零窗口见零；`msync` 返回 0 且窗口改动落进对象；`munmap` 时把窗口改动写回对象并释放 maprefs；`munmap` 后该对象可被回收（若 fd 仍开则 read 仍读到写回内容）。
4. **只读共享映射**：`mmap(SHARED, PROT_READ)` 成功（不占可写权限）；之后 `pwrite` 更新对象，窗口读得到新内容（reload）；窗口本身不产生 flush。
5. **F_SEAL_WRITE/FUTURE_WRITE 交互**：存在任意 `MAP_SHARED` 映射（无论 PROT_READ 还是 PROT_WRITE）时 `F_ADD_SEALS(F_SEAL_WRITE)` → `-EBUSY`，且 seals 不变；仅 `MAP_PRIVATE` 映射时 `F_SEAL_WRITE` → 0；`F_SEAL_FUTURE_WRITE` 有共享映射也 → 0；`munmap` 后 `F_SEAL_WRITE` → 0；已有 `F_SEAL_SEAL` 仍先 `-EPERM`；只读 fd 仍先 `-EPERM`；未知位仍 `-EINVAL`。
6. **映射与对象生命周期**：共享映射存在时关掉最后一个 fd，对象不被回收（`used` 仍 1），已映射窗口内容与 `msync` 仍按对象写回；之后 `munmap` 释放 maprefs 才回收；进程槽重置时清理映射并归还 maprefs；私有映射不增加 maprefs。
7. **下沉路径覆盖**：`sendfile`（memfd 源/目标）、`splice`（memfd 源/目标）、`read_at`/`write_at`、`ftruncate`、`fallocate` 的 memfd 分支在跨调用前先 flush 共享映射、写后 reload，用例验证窗口与对象的值一致。
8. **错误与伪造防护**：flush 时 `copy_from_user` 失败 → 调用返回 `-EFAULT` 且不吞掉窗口外的错误；内容装载到窗口时 `copy_to_user` 失败 → `-EFAULT` 且 fmap 记账/`maprefs` 回滚干净；fmap 槽满 → `-ENOMEM`；不伪造任何成功返回值。
9. **不造假与最小改动**：只改 `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` 与文档；不改 `tools/coverage_gate.py` 与基线、禁 `--update`、不删/注释未覆盖行；做不到的列 §1.2 边界。
10. **构建与门禁**：八档宿主构建/运行 0 failed、0 告警；`linux_abi_gate`、`warn_gate`、`icount_stack_gate`、`coverage_gate.py --jobs 8` 通过（基线 97.60 只升不降、未 `--update`）；13 档并集覆盖率重采并记录，新增未覆盖行给出可达用例或结构性证据。
11. **全量门禁**：全部批次功能做完后统一跑 `ci_gate.py --jobs 8 --timeout 2400`，读数与 T80 基线对照如实记录。
12. **文档与提交**：本判据文档（CRLF）+ `docs/README.md`/`docs/README.en.md`（LF）+ 路线图/已知限制/判据文档 §4 回填；逐文件 `git add`（禁 `-A`/`.`，不碰 17 个用户 WIP）；一次提交推送 `origin master`，不逐批停。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_filemap_t` 增 `is_memfd`/`midx`/`writable`；`lx_memfd_t` 增 `maprefs`；新增 `lx_mmap_memfd()` 与 memfd 映射 flush/reload 助手；`lx_mmap`/`lx_msync`/`lx_munmap`/`lx_ftruncate_core`/`lx_fallocate_core`/`lx_fcntl_seals`/`lx_memfd_read_at`/`lx_memfd_write_at`/`sendfile`/`splice` 接线；`lx_obj_dec` 与 `lx_proc_zero` 归还 maprefs。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t82` 及子函数（`t82_*`，`#if (ARKRTOS_USE_PAGING_FILEMAP == 1)` 守卫，`main` 在 `t_t80(&c);` 之后接线）。
- 路线图 `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`、本判据文档 §4 回填。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现与测试落地

- 生产代码只改 `kernelsrc/src/arkrtos_linux_abi.c`：`lx_filemap_t` 增 `is_memfd`/`midx`/`writable` 三格（`LX_FILEMAP_MAX=2` 未变）；`lx_memfd_t` 增 `maprefs`；新增 `lx_mmap_memfd()`（MAP_PRIVATE 快照 / MAP_SHARED 记账、`MAP_FIXED` 地址判序与装载、`len > LX_MEMFD_BYTES` → `-ENOMEM`、`offset` 4096 对齐）、`lx_memfd_slot_flush()`/`lx_memfd_slot_reload()`、`lx_memfd_maps_flush()`/`lx_memfd_maps_reload()`、`lx_memfd_has_shared_map()`、`lx_memfd_map_unref()`；`lx_mmap`/`lx_msync`/`lx_munmap`/`lx_ftruncate_core`/`lx_fallocate_core`/`lx_fcntl_seals`/`lx_memfd_read_at`/`lx_memfd_write_at`/`sendfile`/`splice` 全部接上「先冲刷共享映射 → 改对象 → 回装共享映射」；`F_SEAL_WRITE` 在 `F_SEAL_SEAL` 检查之后加「存在任意共享映射 → `-EBUSY`」；`lx_obj_dec`/`lx_proc_zero` 归还 `maprefs`。
- 测试只改 `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t82` 及 `t82_*` 助手（`#if (ARKRTOS_USE_PAGING_FILEMAP == 1)` 守卫，`main` 中 `t_t80(&c); t_t82(&c);`），覆盖判据 1–8（含随后追加的判据 8e–8k：共享映射 `len<size` 截断、`MAP_FIXED+PRIVATE` 地址判序与堆顶耗尽、`ftruncate` 缩短后零填充 `copy_to_user` 失败回滚、`munmap` 写回失败保留记账、`sendfile`/`ftruncate`/`fallocate`(PUNCH/KEEP_SIZE) 的 flush/reload 失败传播）。
- 八档宿主读数（`/d/AItools/tmp/t82_tiers.out`，均 exit=0、0 failed、0 告警）：default **12356** / socket **18630** / 64 **18072** / combo **19085** / fork **13154** / sigio **12356** / sigio_socket **18818** / sigio_64 **18260** checks（combo 较 T80 基线 18805 增 280）。

### 4.2 门禁与覆盖率

- 三门禁（`linux_abi_gate` 14 passed / 0 failed；`warn_gate` 322 TU 零告警；`icount_stack_gate` 10 passed / 0 failed）全部 rc=0。
- 官方 `tools/coverage_gate.py --jobs 8`：`COVERAGE-GATE OK`（83 个模块），`arkrtos_linux_abi 97.89%（基线 97.60%）`；基线 97.60 不改、未 `--update`、未改 `tools/coverage_gate.py`。
- 13 档并集覆盖率重采：**97.8924%（20716/21162，未覆盖 446 行）**，对照 T80 的 97.966215%（20472/20897）：未覆盖由 425 → 446（+21），其中 T82 新增代码行带来的未覆盖共 21 行，说明见 §4.3（14 行结构性不可达/ARM 档未跑 + 7 行 T82 新增错误路径经 8e–8k 补测后已全部覆盖；最终未覆盖清单中除 T80 平移行外仅余下述 14 行新增结构性行）。原始数据 `D:/AItools/tmp/cov_t78_data.json`、明细 `D:/AItools/tmp/cov_t78_uncovered.txt`。
- 全量 `ci_gate.py --jobs 8 --timeout 2400` 按用户指示留到全部功能（T83–T85）做完后统一跑，本批未跑。

### 4.3 新增未覆盖行清单与结构性证据（14 行）

| 行号 | 函数 | 结构性证据 |
| --- | --- | --- |
| 3557 | `lx_memfd_slot_flush` | 入口防御 `slot>=LX_PROC_MAX || midx>=LX_MEMFD_MAX` 返回 0：`slot` 由 `lx_proc_cur()` 给出（调度器只产生 `< LX_PROC_MAX` 的合法值），`midx` 来自已通过校验的 `s_fd.pipe`/`fmap.midx`，具体值在合法范围内，条件恒假。 |
| 3561 | `lx_memfd_slot_flush` | `used==0` 返回 0：调用方都先持有指向仍存活对象的引用（有 fd 或 `maprefs>0`），回收路径不会在未解除映射时清 `used`，对象不会提前失活。 |
| 3584 | `lx_memfd_slot_flush` | `n==0` 跳过：flush 已判 `off < size` 且 mmap `len > 0`，按页界取 `n = min(len, size-off)` 必 ≥ 1。 |
| 3604 | `lx_memfd_slot_reload` | 同 3557 的 `slot`/`midx` 入口防御，恒假。 |
| 3691 | `lx_memfd_map_unref` | `midx` 越界防御：仅由 fmap 槽的合法 `midx` 调用。 |
| 3695 | `lx_memfd_map_unref` | `used==0 || maprefs==0` 防御：有映射则 `maprefs>0` 且对象 `used=1`，恒假。 |
| 20770 | `lx_mmap_memfd` | `ARM_EABI` 的 `s_mmap_off_pages` 分支：T82 用例由 `ARM_EABI != 1` 守卫，ARM 档不编入该用例（档位性不可达，非假绿）。 |
| 20772 | `lx_mmap_memfd` | 同上，ARM 档的 `off_pages` 计算分支。 |
| 20779 | `lx_mmap_memfd` | `idx<0 || kind!=LX_FD_MEMFD`：`lx_mmap` 只在已确认 `midx>=0 && kind==LX_FD_MEMFD`（或 fmap 槽 `kind==MEMFD`）后调用，恒假。 |
| 20784 | `lx_mmap_memfd` | open fd 必对应 `used=1` 的对象：对象只在 `refs==0 && maprefs==0` 时回收，持有 fd 时 refs≥1。 |
| 20834 | `lx_mmap_memfd` | `MAP_FIXED` 下 `len > limit - want`：已先判 `len<=4096` 且 `want`/`limit` 均页对齐，`limit-want` 只能是 0 或 ≥4096 的页倍数，对 `want<limit` 的合法分支 `len<=4096` 不会超过余量（`want==limit` 已被 20830 拒绝）。 |
| 20840 | `lx_mmap_memfd` | `end = align_up(want+len) > limit`：`len<=4096` 且页对齐，`align_up(want+len) <= want+4096 <= limit`，恒假。 |
| 20852 | `lx_mmap_memfd` | `start==0` 分支：需 `s_heap_cur` 接近 `ULONG_MAX`，堆游标被限制在 4 MB 窗口内，不可达。 |
| 20862 | `lx_mmap_memfd` | `start + len > limit`：`start` 已页对齐且 `len<=4096`、`limit` 页对齐，前面已保证落入窗口，恒假。 |

### 4.4 与 WSL 差异/订正

- 只读 fd + 可写共享映射：Linux 回 `-EACCES`；本层 memfd fd 一律以 O_RDWR 安装，该分支不可达已从实现删除并中文注释说明，不伪造用例。
- `F_SEAL_WRITE` 阻塞可写共享映射 `-EPERM`（Linux 实际 `-EBUSY`，按探针订正为 `-EBUSY`）；只读共享映射存在时也 `-EBUSY`；`F_SEAL_FUTURE_WRITE` 不加此限制（与 WSL 探针一致）。
- `offset=4096` 越 EOF 映射：零填充且不读越界；共享映射 flush 不撑长对象；`munmap` 成功。
- `splice` memfd→memfd：Linux 至少一端必须为管道的约束下回 `-EINVAL`，本层不做，用例改用 memfd→pipe / pipe→memfd 验证。
- `MAP_SHARED` 多段映射不是同一物理页（每段堆窗口各一份拷贝，按 fmap 槽顺序 flush），跨调用通过入口「先冲后装」保证一致，见 §1.2 第 3 条。

