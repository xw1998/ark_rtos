# ark_vfs（同步副本，勿手改）

本目录由 `tools/sync_ark_vfs.py` 从 ark_vfs 源仓库复制而来。
**不要在这里直接改代码**：改动会在下次同步时被覆盖。改源仓库，再跑同步。

| 项 | 值 |
|---|---|
| 来源 | `D:/工作/git_project/ark_vfs` |
| 源 commit | `6ac4fffef68bdcfa0f6f2623a4495adb1ba7c26c` |
| 工作区 | 干净 |
| 同步日期 | 2027-01-01 |
| 文件数 | 16 |

复制范围：`include/` → `include/`、`src/` → `src/`、
`ports/arkrtos/` → `port/`、`fsdrv/fat/` → `fsdrv/fat/`、
`fsdrv/ext2/` → `fsdrv/ext2/`（`fsdrv/littlefs` 不进内核，主仓走自己的 littlefs 桥）。
**不含** `tests/`：其中的 mock 头与真内核头同名，进构建路径会把真头挡掉。

## 内核侧依赖

端口用到 `arkrtos_dev_name_at()`（kernelsrc/include/arkrtos_dev.h）。
少了它会在链接期报未定义，而不是在运行时出错。
