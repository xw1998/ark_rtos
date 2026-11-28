/**
* @file arkrtos_fdt_overlay.h
* @brief 最小子集的 dtb overlay：把一段 fragment 合并进一棵树，产出新的 blob
* @details 设备树的 overlay 在 Linux 上是一族语法：target-path / target 句柄、
*          __overlay__ 容器、__fixups__ / __symbols__ 两段标签解析、加上
*          "删属性/删节点"。**这里只做其中一支，并且明确拒绝其余部分**：
*
*            - target-path（绝对路径）与 target = <&label> 两种都认：后者按
*              Linux 的同一套机制还原——fragment 想引用的标签写在它的
*              __fixups__ 节点里（"<label> = /fragment@N:target:0"），基树用
*              __symbols__ 节点给出 label -> 绝对路径。占位值必须是
*              0xffffffff（dtc 的写法），否则按"已解析的 phandle"拒绝：
*              本模块不做 phandle 反查，也不猜一个数字指向哪个节点；
*            - __local_fixups__ 仍拒绝（它管的是 fragment 自身的局部 phandle
*              重编号，本子集的 fragment 里不产生这种引用）；
*            - __overlay__ 里的属性覆盖同名属性、新属性追加到节点；
*            - 长度 0 的属性就是"删这个属性"（Linux overlay 的同一约定）。
*              要删的目标不存在时返回 -16，不静默跳过：删除没落地也是错；
*            - __overlay__ 里的子节点作为新子节点追加，**同名子节点直接拒绝**
*              （"合并两棵子树"是另一个语义，这里不猜）；
*            - 删子节点：在 __overlay__ 里写一个与目标同名的子节点，里面只放
*              一条长度 0 的 __delete 属性（本项目编码，见 docs/设备树.md）。
*              目标不存在同样返回 -16；该子节点不得再带别的属性或子节点。
*
*          实现方式是把整棵树**重新拼一遍**：解析仍复用内核那套只读视图，
*          overlay 只负责"读基树 + 读 fragment + 写出新的 struct/strings 段"。
*          输出落在调用方给的 arena 里；成功之后调用方可以
*          arkrtos_fdt_load(arena, cap, arena, out_len) 换成这棵新树。
*
*          失败时**不修改调用方的树**（本模块根本不碰内核那份视图），
*          也**不承诺 arena 内容有效**——只有返回 OK 时 out_len 才有意义。
*
*          开关 ARKRTOS_USE_FDT_OVERLAY 默认 0，且依赖 ARKRTOS_USE_FDT。
*
* @author xw
*/

#ifndef __ARKRTOS_FDT_OVERLAY_H__
#define __ARKRTOS_FDT_OVERLAY_H__

#ifdef __cplusplus
extern "C" {
#endif
#include "arkrtos_types.h"

/* Overlay 的错误码都落在 -11..-15：不与解析器的 -1..-10 混用，
 * 这样日志里的一个数字就能说清"是基树坏了还是 overlay 不支持"。 */
#define ARKRTOS_FDT_ERR_OVERLAY        (-11) /* fragment 形状不认识 */
#define ARKRTOS_FDT_ERR_OVERLAY_TARGET (-12) /* target-path 不存在 / 用了句柄形式 */
#define ARKRTOS_FDT_ERR_OVERLAY_DUP    (-13) /* 新子节点与已有子节点同名 */
#define ARKRTOS_FDT_ERR_OVERLAY_SIZE   (-14) /* 输出 arena 不够大 */
#define ARKRTOS_FDT_ERR_OVERLAY_TAG    (-15) /* 出现本子集不接受的标签段 */
#define ARKRTOS_FDT_ERR_OVERLAY_DEL    (-16) /* 删除目标在基树里不存在 */

/* 输出 arena 至少要能放下：基树 struct + fragment struct + 两边 strings */
#define ARKRTOS_FDT_OVERLAY_MIN_ARENA  4096u

/**
* @brief 把 fragment 合并进 base，写出一个新的 flattened blob。
* @param dst      输出缓冲区（4 字节对齐，容量 cap）
* @param cap      输出缓冲区字节数
* @param base     基树 blob（含 magic 的完整 dtb）
* @param base_len 基树字节数
* @param frag     fragment blob（同上）
* @param frag_len fragment 字节数
* @param out_len  成功时写入新 blob 的字节数（含 header）
* @return ARKRTOS_FDT_OK / -1..-10（基树或 fragment 本身不合法）/
*         -11..-15（overlay 语义不支持，见上面的错误码）
*/
int arkrtos_fdt_overlay(void *dst, uint32 cap,
                        const void *base, uint32 base_len,
                        const void *frag, uint32 frag_len,
                        uint32 *out_len);

/** @brief 错误码的文字解释（只用于日志，不参与判定）。 */
const char *arkrtos_fdt_overlay_reason(int rc);

/**
* @brief 板级提供的 demo fragment（`fdt overlay` 命令拿它做端到端演示）
* @param size 输出 fragment 的字节数（成功时写入）
* @return fragment blob 首地址；0 表示这个板子没有编进 demo fragment
* @details 内核的 shell 只 include 内核头，不 include 板头（port 层刻意把
*          板级头挡在核心源码之外），所以调用点自己看不到这个函数。这里
*          给出声明，与 arkrtos_board_shell_register() 属同一类「板级契约」：
*          ARKRTOS_USE_FDT_OVERLAY == 1 的板子必须提供该符号，否则链接期
*          就会失败——而不是在调用点靠隐式 int 声明把指针截成 32 位。
*          实现见 board/qemu_loongarch64/arkrtos_fdt_overlay_blob.c。
*/
const void *arkrtos_board_fdt_overlay_demo(uint32 *size);

#ifdef __cplusplus
}
#endif

#endif /* __ARKRTOS_FDT_OVERLAY_H__ */
