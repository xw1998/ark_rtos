/**
* @file arktcp_pcap.h
* @brief 把网卡抓到的帧写成标准 pcap 流（Wireshark/tcpdump 可直接打开）。
*
* 设计：
*  - 全部写入经用户提供的 write 回调完成（文件、SD 卡、串口或内存环形缓冲）；
*  - 无动态分配：单帧快照使用模块内静态缓冲，同一时刻只支持一个抓包会话；
*  - 文件头/记录头按小端显式序列化，与时区/主机字节序无关。
*
* 典型用法：
* @code
*   arktcp_pcap_t pc;
*   arktcp_pcap_open(&pc, ARKTCP_PCAP_LINKTYPE_ETHERNET,
*                    ARKTCP_CFG_PCAP_SNAPLEN, my_write, &file);
*   arktcp_netif_set_capture(netif, arktcp_pcap_capture, &pc);
*   ...
*   arktcp_netif_set_capture(netif, NULL, NULL);
*   arktcp_pcap_close(&pc);
* @endcode
*/
#ifndef ARKTCP_PCAP_H
#define ARKTCP_PCAP_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_PCAP_MAGIC            0xA1B2C3D4u
#define ARKTCP_PCAP_VERSION_MAJOR    2u
#define ARKTCP_PCAP_VERSION_MINOR    4u

/** pcap LINKTYPE 取值（与 tcpdump 一致）。 */
#define ARKTCP_PCAP_LINKTYPE_ETHERNET 1
#define ARKTCP_PCAP_LINKTYPE_RAW      101   /**< 无链路头的 IP 报文 */

/** 写入回调：把 len 字节写入底层，返回 0 表示成功、非 0 表示失败。 */
typedef int (*arktcp_pcap_write_fn)(void *arg, const void *buf, uint16_t len);

typedef struct arktcp_pcap {
    arktcp_pcap_write_fn write;
    void *arg;
    uint32_t snaplen;       /**< 单帧最大快照字节数 */
    uint16_t linktype;
    uint8_t open;
    uint32_t packets;       /**< 已写记录数 */
    uint32_t bytes;         /**< 已写数据字节数（不含头） */
    uint32_t dropped;       /**< 写失败或超长截断的计数 */
} arktcp_pcap_t;

#if ARKTCP_CFG_PCAP

/** 打开抓包会话并写出 24 字节 pcap 全局头。snaplen=0 时取配置默认值。 */
arktcp_err_t arktcp_pcap_open(arktcp_pcap_t *pc, uint16_t linktype,
                              uint32_t snaplen,
                              arktcp_pcap_write_fn write, void *arg);

/** 关闭会话（不写任何结束标记；pcap 无结束记录）。 */
void arktcp_pcap_close(arktcp_pcap_t *pc);

/** 写一条报文记录。ts_ms 为提交给抓包的时间（毫秒），由调用方提供；
 *  frame 为完整链路帧，len 超过 snaplen 时截断并计入 dropped。 */
arktcp_err_t arktcp_pcap_write_packet(arktcp_pcap_t *pc, const void *frame,
                                      uint16_t len, uint32_t ts_ms);

/** 直接作为 arktcp_netif_set_capture 的回调使用；arg 指向 arktcp_pcap_t。 */
void arktcp_pcap_capture(struct arktcp_netif *netif,
                         const arktcp_pbuf_t *p, void *arg);

#else /* !ARKTCP_CFG_PCAP */

static inline arktcp_err_t arktcp_pcap_open(arktcp_pcap_t *pc,
                                            uint16_t linktype,
                                            uint32_t snaplen,
                                            arktcp_pcap_write_fn write,
                                            void *arg)
{
    ARKTCP_UNUSED(pc); ARKTCP_UNUSED(linktype); ARKTCP_UNUSED(snaplen);
    ARKTCP_UNUSED(write); ARKTCP_UNUSED(arg);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline void arktcp_pcap_close(arktcp_pcap_t *pc) { ARKTCP_UNUSED(pc); }
static inline arktcp_err_t arktcp_pcap_write_packet(arktcp_pcap_t *pc,
                                                    const void *frame,
                                                    uint16_t len,
                                                    uint32_t ts_ms)
{
    ARKTCP_UNUSED(pc); ARKTCP_UNUSED(frame); ARKTCP_UNUSED(len);
    ARKTCP_UNUSED(ts_ms);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline void arktcp_pcap_capture(struct arktcp_netif *netif,
                                       const arktcp_pbuf_t *p, void *arg)
{
    ARKTCP_UNUSED(netif); ARKTCP_UNUSED(p); ARKTCP_UNUSED(arg);
}

#endif /* ARKTCP_CFG_PCAP */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_PCAP_H */
