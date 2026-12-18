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

（待实现后回填）
