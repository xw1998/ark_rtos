/**
* @file arktcp_ieee802154.h
* @brief IEEE 802.15.4 MAC 帧编解码（非信标网络、数据/应答/命令帧）。
*
* 只做「字节流 <-> 头字段」的确定性转换和 FCS 校验，不涉及射频驱动、
* CSMA/CA 或安全（MAC 安全头按未知长度拒绝解析）。上层的 6LoWPAN 直接
* 使用本模块解析出的载荷。
*/
#ifndef ARKTCP_IEEE802154_H
#define ARKTCP_IEEE802154_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 帧类型（Frame Control 低 3 位）。 */
#define ARKTCP_IEEE802154_FCF_BEACON   0x00u
#define ARKTCP_IEEE802154_FCF_DATA     0x01u
#define ARKTCP_IEEE802154_FCF_ACK      0x02u
#define ARKTCP_IEEE802154_FCF_CMD      0x03u

/** 地址模式。 */
#define ARKTCP_IEEE802154_ADDR_NONE    0u
#define ARKTCP_IEEE802154_ADDR_SHORT   2u
#define ARKTCP_IEEE802154_ADDR_EXT     3u

/** 广播短地址 0xFFFF，未分配短地址 0xFFFE。 */
#define ARKTCP_IEEE802154_SHORT_BCAST  0xFFFFu
#define ARKTCP_IEEE802154_SHORT_NONE   0xFFFEu

/** 固定头部上限：FCF(2)+Seq(1)+DstPAN(2)+DstExt(8)+SrcPAN(2)+SrcExt(8) = 23。 */
#define ARKTCP_IEEE802154_HDR_MAX      23u
/** FCS 长度。 */
#define ARKTCP_IEEE802154_FCS_LEN      2u
/** 802.15.4 单帧 PSDU 上限（不含 FCS）。 */
#define ARKTCP_IEEE802154_PSDU_MAX     127u

/** 解析后的 MAC 头字段（地址按线上字节序保存，便于直接比较）。 */
typedef struct {
    uint8_t frame_type;         /**< 0..3 */
    uint8_t security;           /**< 安全位（1 表示带 Aux Security Header） */
    uint8_t frame_pending;
    uint8_t ack_request;
    uint8_t pan_compress;
    uint8_t seq;                /**< 序列号 */
    uint8_t dst_mode;           /**< NONE / SHORT / EXT */
    uint8_t src_mode;
    uint8_t dst_pan[2];         /**< 小端 PAN ID */
    uint8_t src_pan[2];         /**< PAN 压缩时与 dst_pan 相同 */
    uint8_t dst_short[2];       /**< 小端短地址 */
    uint8_t src_short[2];
    uint8_t dst_ext[8];         /**< 扩展地址，线上顺序 */
    uint8_t src_ext[8];
} arktcp_ieee802154_hdr_t;

/** 构造参数：与解析结构同构，只是缺省字段可置 0。 */
typedef arktcp_ieee802154_hdr_t arktcp_ieee802154_build_t;

/**
* 构造一帧：写入 MAC 头 + 载荷 + FCS。
* @param out   输出缓冲
* @param cap   输出缓冲容量（需 >= 头长 + payload_len + 2）
* @param hdr   头字段（seq 由调用方维护；安全位必须为 0）
* @param payload 载荷（可为 NULL，长度 0 表示空载荷）
* @param payload_len 载荷长度
* @return 写入的总字节数（含 FCS），参数非法或缓冲不足返回负错误码。
*/
int arktcp_ieee802154_build(uint8_t *out, uint16_t cap,
                            const arktcp_ieee802154_build_t *hdr,
                            const void *payload, uint16_t payload_len);

/**
* 解析一帧（不含 FCS 校验；用 arktcp_ieee802154_check_fcs 另做）。
* @param frame 输入帧（含 FCS）
* @param len   帧长度（含 FCS）
* @param hdr   输出头字段
* @return MAC 头长度（>=0，载荷从该偏移开始，长度 = len - 头长 - 2），
*         非法帧返回负错误码。
*/
int arktcp_ieee802154_parse(const uint8_t *frame, uint16_t len,
                            arktcp_ieee802154_hdr_t *hdr);

/** FCS：CRC-16/CCITT-FALSE（poly 0x1021，init 0xFFFF，不反射，不取反）。 */
uint16_t arktcp_ieee802154_fcs(const void *data, uint16_t len);

/** 校验帧尾 2 字节 FCS（线上小端）；正确返回 1，错误返回 0。 */
int arktcp_ieee802154_check_fcs(const uint8_t *frame, uint16_t len);

/** 取载荷指针与长度；hdr_len 为 parse 返回值。 */
const uint8_t *arktcp_ieee802154_payload(const uint8_t *frame, uint16_t len,
                                         int hdr_len, uint16_t *out_len);

/** 短地址是否为广播地址。 */
int arktcp_ieee802154_is_broadcast(const arktcp_ieee802154_hdr_t *hdr);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_IEEE802154_H */
