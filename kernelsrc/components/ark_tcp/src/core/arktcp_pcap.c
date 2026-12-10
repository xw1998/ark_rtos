/**
* @file arktcp_pcap.c
* @brief pcap 流导出实现。
*/
#include "arktcp.h"
#include "arktcp_pcap.h"

#include <string.h>

#if ARKTCP_CFG_PCAP

/* pcap 全局头 24 字节 + 记录头 16 字节，全部小端显式序列化。 */
static void put_le16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
    b[2] = (uint8_t)((v >> 16) & 0xFFu);
    b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* 单帧快照缓冲：pcap 会话同一时刻只支持一个，静态缓冲足够。 */
static uint8_t g_pcap_snap[ARKTCP_CFG_PCAP_SNAPLEN];

arktcp_err_t arktcp_pcap_open(arktcp_pcap_t *pc, uint16_t linktype,
                              uint32_t snaplen,
                              arktcp_pcap_write_fn write, void *arg)
{
    uint8_t hdr[24];

    if (pc == NULL || write == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (snaplen == 0u || snaplen > (uint32_t)ARKTCP_CFG_PCAP_SNAPLEN) {
        snaplen = (uint32_t)ARKTCP_CFG_PCAP_SNAPLEN;
    }
    memset(pc, 0, sizeof(*pc));
    pc->write = write;
    pc->arg = arg;
    pc->snaplen = snaplen;
    pc->linktype = linktype;

    put_le32(&hdr[0], ARKTCP_PCAP_MAGIC);
    put_le16(&hdr[4], ARKTCP_PCAP_VERSION_MAJOR);
    put_le16(&hdr[6], ARKTCP_PCAP_VERSION_MINOR);
    put_le32(&hdr[8], 0u);    /* thiszone */
    put_le32(&hdr[12], 0u);   /* sigfigs */
    put_le32(&hdr[16], snaplen);
    put_le32(&hdr[20], (uint32_t)linktype);
    if (write(arg, hdr, (uint16_t)sizeof(hdr)) != 0) {
        return ARKTCP_ERR_IF;
    }
    pc->open = 1u;
    return ARKTCP_ERR_OK;
}

void arktcp_pcap_close(arktcp_pcap_t *pc)
{
    if (pc != NULL) {
        pc->open = 0u;
    }
}

arktcp_err_t arktcp_pcap_write_packet(arktcp_pcap_t *pc, const void *frame,
                                      uint16_t len, uint32_t ts_ms)
{
    uint8_t rec[16];
    uint32_t incl;

    if (pc == NULL || !pc->open || (frame == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    incl = len;
    if (incl > pc->snaplen) {
        incl = pc->snaplen;
        pc->dropped++;
    }
    put_le32(&rec[0], ts_ms / 1000u);
    put_le32(&rec[4], (ts_ms % 1000u) * 1000u);
    put_le32(&rec[8], incl);
    put_le32(&rec[12], len);
    if (pc->write(pc->arg, rec, (uint16_t)sizeof(rec)) != 0) {
        pc->dropped++;
        return ARKTCP_ERR_IF;
    }
    if (incl > 0u && pc->write(pc->arg, frame, (uint16_t)incl) != 0) {
        pc->dropped++;
        return ARKTCP_ERR_IF;
    }
    pc->packets++;
    pc->bytes += incl;
    return ARKTCP_ERR_OK;
}

void arktcp_pcap_capture(struct arktcp_netif *netif,
                         const arktcp_pbuf_t *p, void *arg)
{
    arktcp_pcap_t *pc = (arktcp_pcap_t *)arg;
    uint16_t len;
    uint16_t snap;

    ARKTCP_UNUSED(netif);
    if (pc == NULL || p == NULL || !pc->open) {
        return;
    }
    len = arktcp_pbuf_totlen(p);
    snap = (uint16_t)((len > pc->snaplen) ? pc->snaplen : len);
    if (snap > (uint16_t)sizeof(g_pcap_snap)) {
        snap = (uint16_t)sizeof(g_pcap_snap);
    }
    (void)arktcp_pbuf_copy_partial(p, g_pcap_snap, snap, 0u);
    (void)arktcp_pcap_write_packet(pc, g_pcap_snap, snap,
                                   arktcp_port_now_ms());
}

#endif /* ARKTCP_CFG_PCAP */
