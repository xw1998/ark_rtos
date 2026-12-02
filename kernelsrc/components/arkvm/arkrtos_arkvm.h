/**
* @file arkrtos_arkvm.h
* @brief ark_vm（RV32I 应用级虚拟机）在 Ark RTOS 上的内核入口
* @details 只在 ARKRTOS_USE_ARKVM=1 的构建里参与编译（见 Kconfig.features 与
*          arkrtos_features.h 的同名缺省）。关档时整目录不编译，镜像与开关引入前
*          逐字节相同。
*
*          「虚拟化应用」是第三种应用形态：不是 App 槽位（.svcapp），也不是
*          MiniApp（内核直调），而是把 RV32I 的 ELF 放进一块 arena 里由解释器
*          执行。好处是同一个 .arkvm 在任何跑 ark_vm 的板子上结果一致，代价是
*          解释执行（约几十倍慢）——所以它面向的是"逻辑沙箱 + 可移植"，不是
*          硬实时。隔离强度等于解释器正确性，不承诺硬件级隔离（Cortex-M 无 MMU）。
*
*          本文件只暴露一条 shell 命令入口，命令表由 arkrtos_shell.c 统一注册。
* @author xw
*/
#ifndef ARKRTOS_ARKVM_H
#define ARKRTOS_ARKVM_H

#include "arkrtos_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
* @brief shell 命令 `vm` 的处理器
* @param argc/argv 与内置命令同构（argv[0] = "vm"）
* @return 0 = 成功；非 0 = 失败（与其它 shell 命令一致）
* @details 子命令：
*              vm run <path> [args...]   从 VFS 读 .arkvm，起一个 VM 任务
*              vm list                   列出实例（编号/任务号/路径/状态）
*              vm kill <n|task id>       停掉一个实例
*              vm stat                   打印最近一次运行的读数
*          命令名只有一条（不新造服务号），子命令都在这一条里分派。
*/
int arkrtos_arkvm_shell_cmd(int argc, char *argv[]);

/**
* @brief 当前在跑的 VM 实例数（诊断用）
*/
uint32 arkrtos_arkvm_running(void);

#ifdef __cplusplus
}
#endif

#endif /* ARKRTOS_ARKVM_H */
