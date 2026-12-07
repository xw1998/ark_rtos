# ark_vm（同步副本，勿手改）

本目录的 `arkvm_amalgam.h` / `arkvm_amalgam.c` 由
`tools/sync_arkvm.py` 从 ark_vm 源仓库生成并复制而来。
**不要在这里直接改代码**：改动会在下次同步时被覆盖。改源仓库，再跑同步。

| 项 | 值 |
|---|---|
| 来源 | ark_vm 源仓库（`tools/amalgamate.py` 产物）@ `6356d399cf00` |
| 同步时检出路径 | `D:/tmp/arkvm022` |
| 源版本 | 0.2.2 |
| guest ABI | 1 |
| 源 commit | `6356d399cf002ef2c53b80b1f250e43aee9b2f87` |
| 工作区 | 干净 |
| 同步日期 | 2026-12-07 |
| 文件数 | 2 |

复制范围：ark_vm 源仓库里 `python tools/amalgamate.py -o <tmp>`
的产物 `arkvm_amalgam.h` + `arkvm_amalgam.c`。
**不含**适配层 `arkrtos_arkvm.c/.h`——那是 Ark RTOS 自己写的
（端口映射、任务/arena 管理、shell 命令），源仓库里没有对应物。

## 内核侧依赖

* 端口函数由 `board/<板>/arkrtos_arkvm_port*.c` 提供（见
  `kernelsrc/include/arkrtos_arkvm_port.h`）。
* 开关：Kconfig `ARKRTOS_USE_ARKVM`（默认 n，depends on VFS）。
* 来源版本由生成头 `kernelsrc/include/arkrtos_arkvm_sync.h` 提供给
  控制台 `vm info`，本表只是给人看的。
