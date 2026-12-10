# ark_tcp（同步副本，勿手改）

本目录由 `tools/sync_ark_tcp.py` 从 ark_tcp 源仓库复制而来。
**不要在这里直接改代码**：改动会在下次同步时被覆盖。改源仓库，再跑同步。

| 项 | 值 |
|---|---|
| 来源 | `D:/工作/git_project/ark_tcp` |
| 源 commit | `2d1085e86392e41640c037211656857e754ed587` |
| 工作区 | 干净 |
| 同步日期 | 2026-12-10 |
| 文件数 | 148 |

复制范围：`include/` → `include/`（含 `include/arktcp/`）、
`src/` → `src/`、`port/arkrtos/` → `port/`、`LICENSE`。

**不含** `test/`（66 个宿主测试文件只在源仓库里跑）、`build/`、
`docs/`、`examples/`、`tools/`、`Makefile` 与全部 `*.gcno` 构建残留。

## 内核侧依赖

端口层用到 `arkrtos_kernel_get_tick()`、`arkrtos_sched_lock/unlock()`、
`arkrtos_task_delay()`（`kernelsrc/include/arkrtos_task.h`、`arkrtos.h`）。
集成适配层在 `kernelsrc/components/ark_tcp/arkrtos_arktcp.{h,c}`，
不随同步覆盖。开关：Kconfig `ARKRTOS_USE_ARK_TCP`（默认 n）。
