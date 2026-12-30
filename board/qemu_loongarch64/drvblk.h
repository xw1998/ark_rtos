/**
* @file drvblk.h
* @brief QEMU `virt`（LoongArch64）板级块设备注册 - RAM 模拟的 NOR 语义设备
* @details 这一块存储只回答一个问题：**在没有 Flash 控制器的平台上，
*          文件系统 / 安装链路上面的每一层能不能照常跑**。
*
*          它不是「假装有 NOR」。三条与真实 NOR 相同的语义被严格实现：
*            - 擦除单位 4 KB，擦完那一段全是 0xFF；
*            - 写只能落在已经是 0xFF 的字节上（NOR 只能把 1 写成 0），
*              attempt 覆写已编程的字节返回 -1，不做"读-改-写"的假动作；
*            - 容量、偏移、擦除对齐全部走 arkrtos_blk 的同一套检查。
*
*          它**不是**什么：QEMU virt 没有片内 Flash 控制器，也没有 SPI NOR，
*          所以这里没有任何编程时序、忙等待、掉电中间态。上真实介质时
*          drvnor.c / drvflash.c 才是那一层，本文件一行都用不上。
*
* @note QEMU virt 其实提供 pflash（`-drive if=pflash`），但那是 32 MB 强对齐
*       的窗口且命令序列（CFI01 + 4 字节宽）与真实 NOR 差别很大；用它只能
*       验证"QEMU 的 pflash 模型"，验不到 RTOS 自己的东西。这里选择 RAM
*       模拟，并在文档里如实标注「介质本身未验证」。
* @author xw
*/

#ifndef __ARKRTOS_QEMU_LA64_DRVBLK_H__
#define __ARKRTOS_QEMU_LA64_DRVBLK_H__

#include "arkrtos_types.h"

/** 注册名（文件系统卷挂在它上面） */
#define ARKRTOS_QEMU_BLK_NAME        "ram0"

/** 容量
 *  @note 最早取 4 MiB 是为了让一份真实静态 hello（623728 B）加一份
 *        libc.so.6（1571208 B）装得下（旧卷 512 KiB 装不下）。T122 在
 *        4 MiB 卷上按闭包拆 4 个 boot 才跑完 6 个发行版动态程序。
 *        T123（按用户授权「扩卷到能同时放下 bash/tar/lua5.4/sqlite3」）
 *        扩到 12 MiB：4 个 Debian loong64 动态程序 + 全部 DT_NEEDED 闭包
 *        合计 9643312 B（签名副本 9643728 B），加上卷上约 0.25 MB 预置
 *        文件与 littlefs 开销后留约 2 MB 余量，可在单次启动内同时放下。
 *        配套把本板内核 RAM 从 8 MB 扩到 16 MB（config 的 CHIP_RAM_SIZE，
 *        卷数组在 .bss 里，链接脚本末尾的 ASSERT 兜底）。
 *        T134（用户指令「带 MMU 的平台资源和单片机不一样，可以放开使用」）
 *        再扩到 16 MiB：7 个 boot 里最大的 Boot C（openssl/ssh/socat 三应用
 *        + 9 个非基线库 + 基线三库）合计 14 651 650 B，叠加预置文件与
 *        littlefs 开销约 0.7 MB，12 MiB 卷装不下。配套把本板内核 RAM 从
 *        20 MB 扩到 24 MB（config 的 CHIP_RAM_SIZE），port 补第四条 PS=22
 *        恒等映射覆盖 24~28 MB；MCU / 非 MMU 板的默认资源不动。
 */
#define ARKRTOS_QEMU_BLK_SIZE        (16u * 1024u * 1024u)

/** 擦除单位（与 littlefs 的 block size 一致） */
#define ARKRTOS_QEMU_BLK_ERASE       (4096u)

/** 第二块盘 ram1：RAM 语义的字节可写块设备（FAT 卷），4 MiB。
 *  与 ram0 的 NOR 语义不同，写允许覆盖任意字节；erase_unit=1（块层要求
 *  擦除单位非 0 且为 2 的幂），erase 把区间填 0xFF。 */
#define ARKRTOS_QEMU_BLK_RAM1_NAME   "ram1"
#define ARKRTOS_QEMU_BLK_RAM1_SIZE   (4u * 1024u * 1024u)

/**
 * @brief 注册 ram0 到块设备层。
 * @return 0 成功；-1 注册失败（表满 / 名字非法 / 描述符缺项）
 */
int32 arkrtos_board_blk_init(void);

/** @brief 已编程的字节数（写成功累计），用于证明"真的写进去了" */
uint32 arkrtos_board_blk_bytes_written(void);

/** @brief 被拒绝的覆写次数（目标字节不是 0xFF），用于证明 NOR 语义在生效 */
uint32 arkrtos_board_blk_write_rejected(void);

/** @brief 擦除次数 */
uint32 arkrtos_board_blk_erase_count(void);

#endif /* __ARKRTOS_QEMU_LA64_DRVBLK_H__ */
