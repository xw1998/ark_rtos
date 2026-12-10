/**
* @file arktcp_mqtt.c
* @brief MQTT 3.1.1 / 5.0 客户端实现。
*
* 报文的固定头 + 变长剩余长度在 tx 缓冲里以「预留 5 字节 → 写体 →
* 回填头部」的方式序列化；收方向在 rx 缓冲里做增量解析，支持粘包/半包。
* 所有状态都在静态结构里，无动态内存。
*/
#include "arktcp_priv.h"
#include "arktcp_mqtt.h"
#include "arktcp_tcp.h"

#include <string.h>

/* 连接状态 */
#define MQ_IDLE       0u
#define MQ_CONNECTING 1u
#define MQ_CONNECTED  2u
#define MQ_AWAIT      3u   /* CONNECT 已发出，等 CONNACK */

/* 控制报文类型（高 4 位） */
#define MQ_CONNECT     0x10u
#define MQ_CONNACK     0x20u
#define MQ_PUBLISH     0x30u
#define MQ_PUBACK      0x40u
#define MQ_PUBREC      0x50u
#define MQ_PUBREL      0x60u
#define MQ_PUBCOMP     0x70u
#define MQ_SUBSCRIBE   0x82u
#define MQ_SUBACK      0x90u
#define MQ_UNSUBSCRIBE 0xA2u
#define MQ_UNSUBACK    0xB0u
#define MQ_PINGREQ     0xC0u
#define MQ_PINGRESP    0xD0u
#define MQ_DISCONNECT  0xE0u

#if ARKTCP_CFG_MQTT_INFLIGHT_BUF > 0
#define MQ_RETX_CAP ARKTCP_CFG_MQTT_INFLIGHT_BUF
#else
#define MQ_RETX_CAP 1
#endif

typedef struct {
    uint8_t used;
    uint8_t retries;
    uint16_t pid;
    uint16_t len;      /* 备份长度，0 = 不重传 */
    uint32_t last_ms;
} mq_inflight_t;

typedef struct {
    uint8_t used;
    uint8_t qos;
    char topic[ARKTCP_CFG_MQTT_TOPIC_MAX];
} mq_sub_t;

typedef struct {
    uint8_t state;
    uint8_t clean;
    uint8_t ver;       /* 4 = 3.1.1，5 = 5.0 */
    uint8_t max_qos;   /* v5 服务端 Maximum QoS，默认 2 */
    uint8_t retain_avail; /* v5 Retain Available，默认 1 */
    uint16_t alias_max;   /* 入方向可用别名上限（本地表容量） */
    uint8_t ping_out;
    uint8_t tx_done;   /* CONNECT 是否已发出 */
    uint8_t will_qos;
    uint8_t will_retain;
    uint16_t keepalive_s;
    uint16_t next_pid;
    uint16_t rx_len;
    uint16_t tx_len;
    uint32_t conn_ms;
    uint32_t last_tx_ms;
    uint32_t ping_ms;
    arktcp_ip4_addr_t server;
    uint16_t port;
    uint8_t rx[ARKTCP_CFG_MQTT_RX_BUF];
    uint8_t tx[ARKTCP_CFG_MQTT_TX_BUF];
    arktcp_tcp_pcb_t *pcb;
    arktcp_mqtt_conn_cb_t on_conn;
    arktcp_mqtt_msg_cb_t on_msg;
    void *arg;
} mqtt_ctx_t;

static mqtt_ctx_t g_mq;
static mq_inflight_t g_inflight[ARKTCP_CFG_MQTT_INFLIGHT];
static uint8_t g_retx[ARKTCP_CFG_MQTT_INFLIGHT][MQ_RETX_CAP];
static mq_sub_t g_subs[ARKTCP_CFG_MQTT_SUBS];
static arktcp_mqtt_stats_t g_mq_stats;

/* v5 入方向主题别名表 */
typedef struct {
    uint16_t alias;
    char topic[ARKTCP_CFG_MQTT_TOPIC_MAX];
} mq_alias_t;
#if ARKTCP_CFG_MQTT_ALIAS_MAX > 0
static mq_alias_t g_alias_in[ARKTCP_CFG_MQTT_ALIAS_MAX];
#endif


/* ---------------------------------------------------------------- */
/* 序列化小工具                                                      */
/* ---------------------------------------------------------------- */
typedef struct {
    uint8_t *buf;
    uint16_t cap;
    uint16_t pos;
} mq_buf_t;

static int mq_put(mq_buf_t *b, const void *d, uint16_t n)
{
    if ((uint32_t)b->pos + n > b->cap) {
        return -1;
    }
    if (d != NULL && n > 0u) {
        memcpy(&b->buf[b->pos], d, n);
    }
    b->pos = (uint16_t)(b->pos + n);
    return 0;
}

static int mq_u8(mq_buf_t *b, uint8_t v)
{
    return mq_put(b, &v, 1u);
}

static int mq_u16(mq_buf_t *b, uint16_t v)
{
    uint8_t t[2];

    t[0] = (uint8_t)(v >> 8);
    t[1] = (uint8_t)(v & 0xFFu);
    return mq_put(b, t, 2u);
}

/** 写入 MQTT 字符串（2 字节长度 + 内容）。 */
static int mq_str(mq_buf_t *b, const char *s)
{
    uint16_t n = (uint16_t)strlen(s);

    if (mq_u16(b, n) != 0) {
        return -1;
    }
    return mq_put(b, s, n);
}

/**
* @brief 回填固定头：体从 buf[5] 开始，把它前移到 buf[1+n] 并写入剩余长度。
*/
static int mq_finish(uint8_t *buf, uint16_t cap, uint16_t *pos, uint8_t hdr0)
{
    uint32_t rem = (uint32_t)(*pos) - 5u;
    uint8_t tmp[4];
    uint8_t n = 0;
    uint32_t v = rem;

    do {
        tmp[n] = (uint8_t)(v % 128u);
        v /= 128u;
        if (v > 0u) {
            tmp[n] |= 0x80u;
        }
        n++;
    } while (v > 0u && n < 4u);
    if ((uint32_t)1u + n + rem > cap) {
        return -1;
    }
    memmove(&buf[1u + n], &buf[5], rem);
    buf[0] = hdr0;
    memcpy(&buf[1], tmp, n);
    *pos = (uint16_t)(1u + n + rem);
    return 0;
}

/* ---------------------------------------------------------------- */
/* MQTT 5 属性编解码                                                 */
/* ---------------------------------------------------------------- */
#if ARKTCP_CFG_MQTT_V5
/** 写变长整数（1..4 字节）。 */
static int mq_varint(mq_buf_t *b, uint32_t v)
{
    uint8_t t[4];
    uint8_t n = 0u;

    do {
        t[n] = (uint8_t)(v % 128u);
        v /= 128u;
        if (v > 0u) {
            t[n] |= 0x80u;
        }
        n++;
    } while (v > 0u && n < 4u);
    return mq_put(b, t, n);
}

/** 读变长整数；成功返回 0 并回填 consumed 与 value。 */
static int mq_rd_varint(const uint8_t *d, uint16_t len, uint16_t *consumed,
                        uint32_t *value)
{
    uint32_t v = 0u;
    uint8_t shift = 0u;
    uint16_t i = 0u;

    while (i < len && i < 4u) {
        uint8_t c = d[i++];
        v |= (uint32_t)(c & 0x7Fu) << shift;
        if ((c & 0x80u) == 0u) {
            *consumed = i;
            *value = v;
            return 0;
        }
        shift = (uint8_t)(shift + 7u);
    }
    return -1;
}

static int mq_pu8(mq_buf_t *b, uint8_t id, uint8_t v)
{
    return (mq_u8(b, id) != 0 || mq_u8(b, v) != 0) ? -1 : 0;
}

static int mq_pu16(mq_buf_t *b, uint8_t id, uint16_t v)
{
    return (mq_u8(b, id) != 0 || mq_u16(b, v) != 0) ? -1 : 0;
}

static int mq_pu32(mq_buf_t *b, uint8_t id, uint32_t v)
{
    uint8_t t[4];

    t[0] = (uint8_t)(v >> 24);
    t[1] = (uint8_t)(v >> 16);
    t[2] = (uint8_t)(v >> 8);
    t[3] = (uint8_t)v;
    return (mq_u8(b, id) != 0 || mq_put(b, t, 4u) != 0) ? -1 : 0;
}

static int mq_pstr(mq_buf_t *b, uint8_t id, const char *str)
{
    return (mq_u8(b, id) != 0 || mq_str(b, str) != 0) ? -1 : 0;
}

static int mq_pbin(mq_buf_t *b, uint8_t id, const uint8_t *d, uint16_t n)
{
    return (mq_u8(b, id) != 0 || mq_u16(b, n) != 0 ||
            mq_put(b, d, n) != 0) ? -1 : 0;
}

/** 把属性块（不带长度前缀）写入主缓冲：变长长度 + 内容。 */
static int mq_props(mq_buf_t *b, const uint8_t *p, uint16_t n)
{
    if (mq_varint(b, n) != 0) {
        return -1;
    }
    return mq_put(b, p, n);
}

/** 已知属性的值长度；未知属性返回 -1。 */
static int mq_prop_len(uint8_t id)
{
    switch (id) {
    case 0x01u:  /* Payload Format Indicator */
    case 0x17u:  /* Request Problem Information */
    case 0x19u:  /* Request Response Information */
    case 0x24u:  /* Maximum QoS */
    case 0x25u:  /* Retain Available */
    case 0x28u:  /* Wildcard Subscription Available */
    case 0x29u:  /* Subscription Identifier Available */
    case 0x2Au:  /* Shared Subscription Available */
        return 1;
    case 0x13u:  /* Server Keep Alive */
    case 0x21u:  /* Receive Maximum */
    case 0x22u:  /* Topic Alias Maximum */
    case 0x23u:  /* Topic Alias */
        return 2;
    case 0x02u:  /* Message Expiry Interval */
    case 0x11u:  /* Session Expiry Interval */
    case 0x18u:  /* Will Delay Interval */
    case 0x27u:  /* Maximum Packet Size */
        return 4;
    case 0x0Bu:  /* Subscription Identifier（变长整数） */
        return -2;
    case 0x03u:  /* Content Type */
    case 0x08u:  /* Response Topic */
    case 0x12u:  /* Assigned Client Identifier */
    case 0x15u:  /* Authentication Method */
    case 0x1Au:  /* Response Information */
    case 0x1Cu:  /* Server Reference */
    case 0x1Fu:  /* Reason String */
        return -3;  /* 2 字节长度 + 内容 */
    case 0x09u:  /* Correlation Data */
    case 0x16u:  /* Authentication Data */
        return -4;  /* 二进制 */
    case 0x26u:  /* User Property（两个字符串） */
        return -5;
    default:
        return -1;
    }
}

/** 从属性块读一个 2 字节长度前缀的字符串，返回内容指针与长度。 */
static const uint8_t *mq_prop_str(const uint8_t *p, uint16_t avail,
                                  uint16_t *out_len)
{
    uint16_t n;

    if (avail < 2u) {
        return NULL;
    }
    n = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
    if ((uint32_t)n + 2u > avail) {
        return NULL;
    }
    *out_len = n;
    return &p[2];
}

/** 扫描属性块，取出主题别名与订阅标识；返回 0 成功。 */
static int mq_scan_pub_props(const uint8_t *p, uint16_t n, uint16_t *alias,
                             uint32_t *sub_id)
{
    uint16_t off = 0u;

    while (off < n) {
        uint8_t id = p[off++];
        int l = mq_prop_len(id);

        if (l == -1) {
            return -1;
        }
        if ((uint16_t)(off + 1u) > n) {
            return -1;
        }
        if (id == 0x23u) {
            if (off + 2u > n) {
                return -1;
            }
            *alias = (uint16_t)(((uint16_t)p[off] << 8) | p[off + 1u]);
            off = (uint16_t)(off + 2u);
        } else if (id == 0x0Bu) {
            uint16_t used = 0u;
            uint32_t v = 0u;
            if (mq_rd_varint(&p[off], (uint16_t)(n - off), &used, &v) != 0) {
                return -1;
            }
            *sub_id = v;
            off = (uint16_t)(off + used);
        } else if (l > 0) {
            off = (uint16_t)(off + (uint16_t)l);
        } else if (l == -2) {
            uint16_t used = 0u;
            uint32_t v = 0u;
            if (mq_rd_varint(&p[off], (uint16_t)(n - off), &used, &v) != 0) {
                return -1;
            }
            off = (uint16_t)(off + used);
        } else if (l == -3 || l == -4) {
            uint16_t sl = 0u;
            if (mq_prop_str(&p[off], (uint16_t)(n - off), &sl) == NULL) {
                return -1;
            }
            off = (uint16_t)(off + 2u + sl);
        } else { /* -5 用户属性：两个字符串 */
            uint16_t sl = 0u;
            const uint8_t *q = mq_prop_str(&p[off], (uint16_t)(n - off), &sl);
            if (q == NULL) {
                return -1;
            }
            off = (uint16_t)(off + 2u + sl);
            q = mq_prop_str(&p[off], (uint16_t)(n - off), &sl);
            if (q == NULL) {
                return -1;
            }
            off = (uint16_t)(off + 2u + sl);
        }
        if (off > n) {
            return -1;
        }
    }
    return 0;
}

/** 解析 CONNACK 属性，更新连接参数。 */
static void mq_parse_connack_props(mqtt_ctx_t *c, const uint8_t *p, uint16_t n)
{
    uint16_t off = 0u;

    while (off < n) {
        uint8_t id = p[off++];
        int l = mq_prop_len(id);

        if (l == -1) {
            return;
        }
        if (id == 0x24u) {          /* Maximum QoS */
            if (off < n) {
                c->max_qos = p[off];
            }
        } else if (id == 0x25u) {   /* Retain Available */
            if (off < n) {
                c->retain_avail = p[off];
            }
        }
        if (l > 0) {
            off = (uint16_t)(off + (uint16_t)l);
        } else if (l == -2) {
            uint16_t used = 0u;
            uint32_t v = 0u;
            if (mq_rd_varint(&p[off], (uint16_t)(n - off), &used, &v) != 0) {
                return;
            }
            off = (uint16_t)(off + used);
        } else if (l == -3 || l == -4) {
            uint16_t sl = 0u;
            if (mq_prop_str(&p[off], (uint16_t)(n - off), &sl) == NULL) {
                return;
            }
            off = (uint16_t)(off + 2u + sl);
        } else {
            uint16_t sl = 0u;
            const uint8_t *q = mq_prop_str(&p[off], (uint16_t)(n - off), &sl);
            if (q == NULL) {
                return;
            }
            off = (uint16_t)(off + 2u + sl);
            q = mq_prop_str(&p[off], (uint16_t)(n - off), &sl);
            if (q == NULL) {
                return;
            }
            off = (uint16_t)(off + 2u + sl);
        }
        if (off > n) {
            return;
        }
    }
}

/** 别名表：登记 / 查表。 */
static void mq_alias_set(uint16_t alias, const char *topic, uint16_t tlen)
{
#if ARKTCP_CFG_MQTT_ALIAS_MAX > 0
    uint8_t i;

    if (alias == 0u || tlen >= (uint16_t)ARKTCP_CFG_MQTT_TOPIC_MAX) {
        return;
    }
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_MQTT_ALIAS_MAX; i++) {
        if (g_alias_in[i].alias == alias || g_alias_in[i].alias == 0u) {
            g_alias_in[i].alias = alias;
            memcpy(g_alias_in[i].topic, topic, tlen);
            g_alias_in[i].topic[tlen] = '\0';
            return;
        }
    }
    /* 表满：覆盖第 0 项 */
    g_alias_in[0].alias = alias;
    memcpy(g_alias_in[0].topic, topic, tlen);
    g_alias_in[0].topic[tlen] = '\0';
#else
    ARKTCP_UNUSED(alias);
    ARKTCP_UNUSED(topic);
    ARKTCP_UNUSED(tlen);
#endif
}

static const char *mq_alias_get(uint16_t alias)
{
#if ARKTCP_CFG_MQTT_ALIAS_MAX > 0
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_MQTT_ALIAS_MAX; i++) {
        if (g_alias_in[i].alias == alias && alias != 0u) {
            return g_alias_in[i].topic;
        }
    }
#else
    ARKTCP_UNUSED(alias);
#endif
    return NULL;
}
#endif /* ARKTCP_CFG_MQTT_V5 */

/* ---------------------------------------------------------------- */
/* 发送与连接管理                                                    */
/* ---------------------------------------------------------------- */
static arktcp_err_t mq_flush(mqtt_ctx_t *c, const uint8_t *data, uint16_t len)
{
    uint16_t off = 0;

    if (c->pcb == NULL) {
        return ARKTCP_ERR_CONN;
    }
    while (off < len) {
        int n = arktcp_tcp_write(c->pcb, &data[off], (uint16_t)(len - off),
                                 ARKTCP_TCP_WRITE_FLAG_COPY);
        if (n <= 0) {
            return ARKTCP_ERR_MEM;
        }
        off = (uint16_t)(off + n);
    }
    arktcp_tcp_output(c->pcb);
    c->last_tx_ms = arktcp_port_now_ms();
    return ARKTCP_ERR_OK;
}

/** 收尾：摘除连接、复位会话、按需回调。不重入。 */
static void mq_release(mqtt_ctx_t *c, arktcp_err_t err, int notify)
{
    arktcp_tcp_pcb_t *pcb = c->pcb;
    arktcp_mqtt_conn_cb_t cb = c->on_conn;
    void *arg = c->arg;

    c->state = MQ_IDLE;
    c->pcb = NULL;
    c->rx_len = 0;
    c->ping_out = 0;
    c->tx_done = 0;
    memset(g_inflight, 0, sizeof(g_inflight));
    if (err != ARKTCP_ERR_OK && err != ARKTCP_ERR_INPROGRESS) {
        g_mq_stats.errors++;
    }
    if (pcb != NULL) {
        (void)arktcp_tcp_abort(pcb);
    }
    c->on_conn = NULL;
    c->on_msg = NULL;
    c->arg = NULL;
    if (notify && cb != NULL) {
        cb(arg, 0, err);
    }
}

/* ---------------------------------------------------------------- */
/* 报文发送                                                          */
/* ---------------------------------------------------------------- */
static uint16_t mq_alloc_pid(mqtt_ctx_t *c)
{
    uint8_t i;

    for (;;) {
        c->next_pid = (uint16_t)(c->next_pid + 1u);
        if (c->next_pid == 0u) {
            c->next_pid = 1u;
        }
        for (i = 0; i < ARKTCP_CFG_MQTT_INFLIGHT; i++) {
            if (g_inflight[i].used && g_inflight[i].pid == c->next_pid) {
                break;
            }
        }
        if (i == ARKTCP_CFG_MQTT_INFLIGHT) {
            return c->next_pid;
        }
    }
}

static arktcp_err_t mq_send_ack(mqtt_ctx_t *c, uint8_t hdr0, uint16_t pid)
{
    uint8_t pkt[4];

    pkt[0] = hdr0;
    pkt[1] = 2u;
    pkt[2] = (uint8_t)(pid >> 8);
    pkt[3] = (uint8_t)(pid & 0xFFu);
    return mq_flush(c, pkt, 4u);
}

static arktcp_err_t mq_send_ping(mqtt_ctx_t *c)
{
    uint8_t pkt[2];

    pkt[0] = MQ_PINGREQ;
    pkt[1] = 0u;
    return mq_flush(c, pkt, 2u);
}

/* ---------------------------------------------------------------- */
/* 报文接收                                                          */
/* ---------------------------------------------------------------- */
static void mq_dispatch(mqtt_ctx_t *c, uint8_t hdr, const uint8_t *d,
                        uint16_t len)
{
    uint8_t type = (uint8_t)(hdr & 0xF0u);

    switch (type) {
    case MQ_CONNACK:
        if (len < 2u) {
            break;
        }
        g_mq_stats.connacks++;
        {
            uint8_t rc = d[1];
            int ok;

#if ARKTCP_CFG_MQTT_V5
            if (c->ver == ARKTCP_MQTT_V5) {
                uint16_t used = 0u;
                uint32_t plen = 0u;

                /* v5：d[1] 是原因码，之后是属性块 */
                if (len >= 3u &&
                    mq_rd_varint(&d[2], (uint16_t)(len - 2u), &used,
                                 &plen) == 0 &&
                    (uint32_t)used + plen <= (uint32_t)(len - 2u)) {
                    mq_parse_connack_props(c, &d[2 + used], (uint16_t)plen);
                }
                ok = (rc < 0x80u) ? 1 : 0;
            } else
#endif
            {
                ok = (rc == ARKTCP_MQTT_ACCEPTED) ? 1 : 0;
            }
            if (!ok) {
                mq_release(c, ARKTCP_ERR_CONN, 1);
                break;
            }
            {
                uint8_t i;
                c->state = MQ_CONNECTED;
                if (c->on_conn != NULL) {
                    c->on_conn(c->arg, 1, ARKTCP_ERR_OK);
                }
                /* clean_session=0：自动重订已登记主题 */
                if (!c->clean) {
                    for (i = 0; i < ARKTCP_CFG_MQTT_SUBS; i++) {
                        if (g_subs[i].used) {
                            (void)arktcp_mqtt_subscribe(g_subs[i].topic,
                                                        g_subs[i].qos);
                        }
                    }
                }
            }
            break;
        }

    case MQ_PUBLISH: {
        arktcp_mqtt_msg_t msg;
        uint16_t tl;
        uint16_t off;

        if (len < 2u) {
            break;
        }
        tl = (uint16_t)(((uint16_t)d[0] << 8) | d[1]);
        if ((uint32_t)tl + 2u > len) {
            break;
        }
        off = (uint16_t)(2u + tl);
        msg.qos = (uint8_t)((hdr >> 1) & 0x03u);
        msg.retain = (uint8_t)(hdr & 0x01u);
        msg.dup = (uint8_t)((hdr >> 3) & 0x01u);
        msg.packet_id = 0u;
        if (msg.qos > 0u) {
            if ((uint32_t)off + 2u > len) {
                break;
            }
            msg.packet_id = (uint16_t)(((uint16_t)d[off] << 8) | d[off + 1u]);
            off = (uint16_t)(off + 2u);
        }
        msg.ver = c->ver;
        msg.topic_alias = 0u;
        msg.subscription_id = 0u;
        msg.props = NULL;
        msg.props_len = 0u;
#if ARKTCP_CFG_MQTT_V5
        if (c->ver == ARKTCP_MQTT_V5) {
            uint16_t used = 0u;
            uint32_t plen = 0u;
            const uint8_t *pp = &d[off];

            if (mq_rd_varint(pp, (uint16_t)(len - off), &used, &plen) != 0 ||
                (uint32_t)used + plen > (uint32_t)(len - off)) {
                break;
            }
            msg.props = &pp[used];
            msg.props_len = (uint16_t)plen;
            if (mq_scan_pub_props(&pp[used], (uint16_t)plen, &msg.topic_alias,
                                  &msg.subscription_id) != 0) {
                break;
            }
            off = (uint16_t)(off + used + plen);
            if (tl > 0u && msg.topic_alias != 0u) {
                mq_alias_set(msg.topic_alias, (const char *)&d[2], tl);
            }
            if (tl == 0u && msg.topic_alias != 0u) {
                const char *full = mq_alias_get(msg.topic_alias);
                if (full == NULL) {
                    break;   /* 未知别名，无法还原主题 */
                }
                msg.topic = full;
                msg.topic_len = (uint16_t)strlen(full);
            } else {
                msg.topic = (const char *)&d[2];
                msg.topic_len = tl;
            }
        } else
#endif
        {
            msg.topic = (const char *)&d[2];
            msg.topic_len = tl;
        }
        msg.payload = &d[off];
        msg.payload_len = (uint16_t)(len - off);
        g_mq_stats.pubs_in++;
        if (c->on_msg != NULL) {
            c->on_msg(c->arg, &msg);
        }
        if (msg.qos == 1u) {
            (void)mq_send_ack(c, MQ_PUBACK, msg.packet_id);
        } else if (msg.qos == 2u) {
            (void)mq_send_ack(c, MQ_PUBREC, msg.packet_id);
        }
        break;
    }

    case MQ_PUBACK:
    case MQ_PUBCOMP: {
        uint16_t pid;
        uint8_t i;

        if (len < 2u) {
            break;
        }
        pid = (uint16_t)(((uint16_t)d[0] << 8) | d[1]);
        for (i = 0; i < ARKTCP_CFG_MQTT_INFLIGHT; i++) {
            if (g_inflight[i].used && g_inflight[i].pid == pid) {
                g_inflight[i].used = 0;
                g_inflight[i].len = 0;
                break;
            }
        }
        break;
    }

    case MQ_PUBREC: {
        uint16_t pid;

        if (len < 2u) {
            break;
        }
        pid = (uint16_t)(((uint16_t)d[0] << 8) | d[1]);
        (void)mq_send_ack(c, MQ_PUBREL, pid);
        break;
    }

    case MQ_PUBREL: {
        uint16_t pid;

        if (len < 2u) {
            break;
        }
        pid = (uint16_t)(((uint16_t)d[0] << 8) | d[1]);
        (void)mq_send_ack(c, MQ_PUBCOMP, pid);
        break;
    }

    case MQ_PINGRESP:
        c->ping_out = 0;
        break;

    case MQ_SUBACK:
        g_mq_stats.subacks++;
#if ARKTCP_CFG_MQTT_V5
        if (c->ver == ARKTCP_MQTT_V5 && len >= 2u) {
            uint16_t used = 0u;
            uint32_t plen = 0u;
            if (mq_rd_varint(&d[2], (uint16_t)(len - 2u), &used, &plen) == 0 &&
                (uint32_t)(2u + used + plen) < (uint32_t)len) {
                g_mq_stats.last_suback_reason = d[2u + used + plen];
            }
        }
#endif
        break;

    case MQ_UNSUBACK:
        g_mq_stats.unsubacks++;
#if ARKTCP_CFG_MQTT_V5
        if (c->ver == ARKTCP_MQTT_V5 && len >= 2u) {
            uint16_t used = 0u;
            uint32_t plen = 0u;
            if (mq_rd_varint(&d[2], (uint16_t)(len - 2u), &used, &plen) == 0 &&
                (uint32_t)(2u + used + plen) < (uint32_t)len) {
                g_mq_stats.last_unsuback_reason = d[2u + used + plen];
            }
        }
#endif
        break;

    default:
        break;
    }
}

/** 增量解析 rx 缓冲；返回 -1 表示已因错误释放连接。 */
static int mq_rx_parse(mqtt_ctx_t *c)
{
    while (c->rx_len >= 2u) {
        uint32_t rem = 0;
        uint8_t shift = 0;
        uint16_t i = 1u;
        int complete = 0;

        while (i < c->rx_len) {
            uint8_t b = c->rx[i++];
            if (shift > 21u) {
                mq_release(c, ARKTCP_ERR_BUF, 1);
                return -1;
            }
            rem |= (uint32_t)(b & 0x7Fu) << shift;
            shift = (uint8_t)(shift + 7u);
            if ((b & 0x80u) == 0u) {
                complete = 1;
                break;
            }
        }
        if (!complete) {
            return 0;                     /* 变长长度还没收全 */
        }
        if ((uint32_t)c->rx_len < (uint32_t)i + rem) {
            if ((uint32_t)i + rem > (uint32_t)sizeof(c->rx)) {
                mq_release(c, ARKTCP_ERR_BUF, 1);
                return -1;
            }
            return 0;                     /* 包体未收全 */
        }
        mq_dispatch(c, c->rx[0], &c->rx[i], (uint16_t)rem);
        if (c->state == MQ_IDLE) {
            return -1;                    /* 报文处理里释放了连接 */
        }
        c->rx_len = (uint16_t)(c->rx_len - (uint16_t)(i + rem));
        if (c->rx_len > 0u) {
            memmove(c->rx, &c->rx[i + rem], c->rx_len);
        }
    }
    return 0;
}

static arktcp_err_t mq_recv(void *arg, arktcp_tcp_pcb_t *pcb,
                            arktcp_err_t err)
{
    mqtt_ctx_t *c = (mqtt_ctx_t *)arg;

    ARKTCP_UNUSED(pcb);
    if (c == NULL || c->state == MQ_IDLE) {
        return ARKTCP_ERR_OK;
    }
    if (c->state == MQ_CONNECTING) {
        if (err != ARKTCP_ERR_OK && err != ARKTCP_ERR_INPROGRESS) {
            mq_release(c, err, 1);
            return ARKTCP_ERR_OK;
        }
        if (!c->tx_done &&
            arktcp_tcp_state(c->pcb) == ARKTCP_TCP_ESTABLISHED) {
            arktcp_err_t e = mq_flush(c, c->tx, c->tx_len);
            if (e != ARKTCP_ERR_OK) {
                mq_release(c, e, 1);
            } else {
                c->tx_done = 1u;
                c->state = MQ_AWAIT;
            }
        }
        return ARKTCP_ERR_OK;
    }
    if (err != ARKTCP_ERR_OK && err != ARKTCP_ERR_INPROGRESS) {
        mq_release(c, err, 1);
        return ARKTCP_ERR_OK;
    }
    for (;;) {
        uint16_t space = (uint16_t)(sizeof(c->rx) - c->rx_len);
        int n;

        if (space == 0u) {
            mq_release(c, ARKTCP_ERR_BUF, 1);
            return ARKTCP_ERR_OK;
        }
        n = arktcp_tcp_read(c->pcb, &c->rx[c->rx_len], space);
        if (n <= 0) {
            break;
        }
        arktcp_tcp_recved(c->pcb, (uint16_t)n);
        c->rx_len = (uint16_t)(c->rx_len + (uint16_t)n);
        if (mq_rx_parse(c) != 0) {
            return ARKTCP_ERR_OK;
        }
    }
    if (arktcp_tcp_state(c->pcb) == ARKTCP_TCP_CLOSE_WAIT) {
        mq_release(c, ARKTCP_ERR_CLSD, 1);
    }
    return ARKTCP_ERR_OK;
}

static arktcp_err_t mq_sent(void *arg, arktcp_tcp_pcb_t *pcb, uint16_t space)
{
    mqtt_ctx_t *c = (mqtt_ctx_t *)arg;

    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(space);
    if (c == NULL || c->state == MQ_IDLE) {
        return ARKTCP_ERR_OK;
    }
    if (c->state == MQ_CONNECTING && !c->tx_done &&
        arktcp_tcp_state(c->pcb) == ARKTCP_TCP_ESTABLISHED) {
        if (mq_flush(c, c->tx, c->tx_len) == ARKTCP_ERR_OK) {
            c->tx_done = 1u;
            c->state = MQ_AWAIT;
        }
    }
    return ARKTCP_ERR_OK;
}

static void mq_err(void *arg, arktcp_err_t err)
{
    mqtt_ctx_t *c = (mqtt_ctx_t *)arg;

    if (c == NULL || c->state == MQ_IDLE) {
        return;
    }
    c->pcb = NULL;
    mq_release(c, err, 1);
}

/* ---------------------------------------------------------------- */
/* 对外接口                                                          */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_mqtt_init(void)
{
    memset(&g_mq, 0, sizeof(g_mq));
    memset(g_inflight, 0, sizeof(g_inflight));
    memset(g_subs, 0, sizeof(g_subs));
    memset(&g_mq_stats, 0, sizeof(g_mq_stats));
#if ARKTCP_CFG_MQTT_V5 && ARKTCP_CFG_MQTT_ALIAS_MAX > 0
    memset(g_alias_in, 0, sizeof(g_alias_in));
#endif
    g_mq.state = MQ_IDLE;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_mqtt_connect(const arktcp_ip4_addr_t *server, uint16_t port,
                                 const char *client_id, const char *user,
                                 const char *pass, const char *will_topic,
                                 const uint8_t *will_msg, uint16_t will_len,
                                 uint8_t will_qos, uint8_t will_retain,
                                 uint8_t clean_session, uint16_t keepalive_s,
                                 arktcp_mqtt_conn_cb_t on_conn,
                                 arktcp_mqtt_msg_cb_t on_msg, void *arg)
{
    return arktcp_mqtt_connect_ex(server, port, ARKTCP_MQTT_V311, client_id,
                                  user, pass, will_topic, will_msg, will_len,
                                  will_qos, will_retain, clean_session,
                                  keepalive_s, NULL, on_conn, on_msg, arg);
}

arktcp_err_t arktcp_mqtt_connect_ex(const arktcp_ip4_addr_t *server,
                                    uint16_t port, uint8_t version,
                                    const char *client_id, const char *user,
                                    const char *pass, const char *will_topic,
                                    const uint8_t *will_msg, uint16_t will_len,
                                    uint8_t will_qos, uint8_t will_retain,
                                    uint8_t clean_session, uint16_t keepalive_s,
                                    const arktcp_mqtt_props_t *props,
                                    arktcp_mqtt_conn_cb_t on_conn,
                                    arktcp_mqtt_msg_cb_t on_msg, void *arg)
{
    mqtt_ctx_t *c = &g_mq;
    mq_buf_t b;
    uint8_t flags = 0;
    arktcp_err_t err;

    if (server == NULL || client_id == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (c->state != MQ_IDLE) {
        return ARKTCP_ERR_USE;
    }
    /* 保留订阅表，重连后可自动重订 */
    memset(g_inflight, 0, sizeof(g_inflight));
#if ARKTCP_CFG_MQTT_V5 && ARKTCP_CFG_MQTT_ALIAS_MAX > 0
    memset(g_alias_in, 0, sizeof(g_alias_in));
#endif
    c->rx_len = 0;
    c->ping_out = 0;
    c->tx_done = 0;
    c->next_pid = 0;
    c->clean = (uint8_t)(clean_session ? 1u : 0u);
    c->ver = (version == ARKTCP_MQTT_V5) ? ARKTCP_MQTT_V5 : ARKTCP_MQTT_V311;
    c->max_qos = 2u;
    c->retain_avail = 1u;
    c->keepalive_s = keepalive_s;
    c->will_qos = (uint8_t)(will_qos & 0x03u);
    c->will_retain = (uint8_t)(will_retain ? 1u : 0u);
    c->server = *server;
    c->port = (port != 0u) ? port : ARKTCP_MQTT_PORT;
    c->on_conn = on_conn;
    c->on_msg = on_msg;
    c->arg = arg;

    b.buf = c->tx;
    b.cap = (uint16_t)sizeof(c->tx);
    b.pos = 5u;
    if (mq_str(&b, "MQTT") != 0 || mq_u8(&b, c->ver) != 0) {
        return ARKTCP_ERR_MEM;
    }
    if (user != NULL) {
        flags |= 0x80u;
        if (pass != NULL) {
            flags |= 0x40u;
        }
    }
    if (will_topic != NULL) {
        flags |= 0x04u;
        flags |= (uint8_t)((c->will_qos & 0x03u) << 3);
        if (c->will_retain) {
            flags |= 0x20u;
        }
    }
    if (c->clean) {
        flags |= 0x02u;
    }
    if (mq_u8(&b, flags) != 0 || mq_u16(&b, keepalive_s) != 0) {
        return ARKTCP_ERR_MEM;
    }
#if ARKTCP_CFG_MQTT_V5
    if (c->ver == ARKTCP_MQTT_V5) {
        uint8_t pr[192];
        mq_buf_t pb;
        int bad;

        pb.buf = pr;
        pb.cap = (uint16_t)sizeof(pr);
        pb.pos = 0u;
        bad = 0;
        if (props != NULL) {
            if (props->session_expiry != 0u) {
                bad |= mq_pu32(&pb, 0x11u, props->session_expiry);
            }
            if (props->receive_maximum != 0u) {
                bad |= mq_pu16(&pb, 0x21u, props->receive_maximum);
            }
            if (props->max_packet_size != 0u) {
                bad |= mq_pu32(&pb, 0x27u, props->max_packet_size);
            }
            if (props->topic_alias_max != 0u) {
                bad |= mq_pu16(&pb, 0x22u, props->topic_alias_max);
            }
            if (props->request_response_info != 0u) {
                bad |= mq_pu8(&pb, 0x19u, 1u);
            }
            if (props->request_problem_info != 0xFFu) {
                bad |= mq_pu8(&pb, 0x17u, props->request_problem_info);
            }
            if (props->user_key != NULL && props->user_val != NULL) {
                bad |= mq_u8(&pb, 0x26u);
                bad |= mq_str(&pb, props->user_key);
                bad |= mq_str(&pb, props->user_val);
            }
        }
        if (bad != 0 || mq_props(&b, pr, pb.pos) != 0) {
            return ARKTCP_ERR_MEM;
        }
    }
#endif
    if (mq_str(&b, client_id) != 0) {
        return ARKTCP_ERR_MEM;
    }
    if (will_topic != NULL) {
#if ARKTCP_CFG_MQTT_V5
        if (c->ver == ARKTCP_MQTT_V5) {
            uint8_t wp[16];
            mq_buf_t wb;
            uint16_t wl = 0u;

            wb.buf = wp;
            wb.cap = (uint16_t)sizeof(wp);
            wb.pos = 0u;
            if (props != NULL && props->will_delay != 0u) {
                if (mq_pu32(&wb, 0x18u, props->will_delay) != 0) {
                    return ARKTCP_ERR_MEM;
                }
            }
            wl = wb.pos;
            if (mq_props(&b, wp, wl) != 0) {
                return ARKTCP_ERR_MEM;
            }
        }
#endif
        if (mq_str(&b, will_topic) != 0 || mq_u16(&b, will_len) != 0 ||
            mq_put(&b, will_msg, will_len) != 0) {
            return ARKTCP_ERR_MEM;
        }
    }
    if (user != NULL && mq_str(&b, user) != 0) {
        return ARKTCP_ERR_MEM;
    }
    if (user != NULL && pass != NULL && mq_str(&b, pass) != 0) {
        return ARKTCP_ERR_MEM;
    }
    if (mq_finish(c->tx, (uint16_t)sizeof(c->tx), &b.pos, MQ_CONNECT) != 0) {
        return ARKTCP_ERR_MEM;
    }
    c->tx_len = b.pos;

    c->pcb = arktcp_tcp_new();
    if (c->pcb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    arktcp_tcp_recv_cb(c->pcb, mq_recv, c);
    arktcp_tcp_err_cb(c->pcb, mq_err, c);
    arktcp_tcp_sent_cb(c->pcb, mq_sent, c);
    c->state = MQ_CONNECTING;
    c->conn_ms = arktcp_port_now_ms();
    g_mq_stats.connects++;
    err = arktcp_tcp_connect(c->pcb, &c->server, c->port);
    if (err != ARKTCP_ERR_OK && err != ARKTCP_ERR_INPROGRESS) {
        c->pcb = NULL;
        c->state = MQ_IDLE;
        return err;
    }
    return ARKTCP_ERR_INPROGRESS;
}

arktcp_err_t arktcp_mqtt_disconnect(void)
{
    mqtt_ctx_t *c = &g_mq;
    arktcp_tcp_pcb_t *pcb;

    if (c->state == MQ_IDLE) {
        return ARKTCP_ERR_OK;
    }
    pcb = c->pcb;
    c->state = MQ_IDLE;
    c->pcb = NULL;
    c->on_conn = NULL;
    c->on_msg = NULL;
    c->arg = NULL;
    memset(g_inflight, 0, sizeof(g_inflight));
    if (pcb != NULL) {
        if (arktcp_tcp_state(pcb) == ARKTCP_TCP_ESTABLISHED) {
            uint8_t pkt[2];
            pkt[0] = MQ_DISCONNECT;
            pkt[1] = 0u;
            (void)arktcp_tcp_write(pcb, pkt, 2u, ARKTCP_TCP_WRITE_FLAG_COPY);
            arktcp_tcp_output(pcb);
        }
        (void)arktcp_tcp_close(pcb);
    }
    return ARKTCP_ERR_OK;
}

void arktcp_mqtt_abort(void)
{
    if (g_mq.state != MQ_IDLE) {
        mq_release(&g_mq, ARKTCP_ERR_ABRT, 0);
    }
}

int arktcp_mqtt_is_connected(void)
{
    return (g_mq.state == MQ_CONNECTED) ? 1 : 0;
}

static mq_sub_t *mq_sub_find(const char *topic)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MQTT_SUBS; i++) {
        if (g_subs[i].used && strcmp(g_subs[i].topic, topic) == 0) {
            return &g_subs[i];
        }
    }
    return NULL;
}

int arktcp_mqtt_subscribe(const char *topic, uint8_t qos)
{
    return arktcp_mqtt_subscribe_ex(topic, qos, NULL);
}

int arktcp_mqtt_subscribe_ex(const char *topic, uint8_t qos,
                             const arktcp_mqtt_sub_opts_t *opts)
{
    mqtt_ctx_t *c = &g_mq;
    mq_buf_t b;
    uint16_t pid;
    mq_sub_t *sub;
    uint8_t opt = 0u;

    if (c->state != MQ_CONNECTED) {
        return (int)ARKTCP_ERR_CONN;
    }
    if (topic == NULL || strlen(topic) >= (size_t)ARKTCP_CFG_MQTT_TOPIC_MAX) {
        return (int)ARKTCP_ERR_VAL;
    }
    sub = mq_sub_find(topic);
    if (sub == NULL) {
        uint8_t i;
        for (i = 0; i < ARKTCP_CFG_MQTT_SUBS; i++) {
            if (!g_subs[i].used) {
                sub = &g_subs[i];
                break;
            }
        }
        if (sub == NULL) {
            return (int)ARKTCP_ERR_MEM;
        }
    }
    if (c->max_qos != 0u && qos > c->max_qos) {
        qos = c->max_qos;
    }
    opt = (uint8_t)(qos & 0x03u);
    if (opts != NULL) {
        if (opts->no_local) {
            opt |= 0x04u;
        }
        if (opts->retain_as_published) {
            opt |= 0x08u;
        }
        opt |= (uint8_t)((opts->retain_handling & 0x03u) << 4);
    }
    pid = mq_alloc_pid(c);
    b.buf = c->tx;
    b.cap = (uint16_t)sizeof(c->tx);
    b.pos = 5u;
    if (mq_u16(&b, pid) != 0) {
        return (int)ARKTCP_ERR_MEM;
    }
#if ARKTCP_CFG_MQTT_V5
    if (c->ver == ARKTCP_MQTT_V5 && mq_props(&b, NULL, 0u) != 0) {
        return (int)ARKTCP_ERR_MEM;
    }
#endif
    if (mq_str(&b, topic) != 0 || mq_u8(&b, opt) != 0 ||
        mq_finish(c->tx, (uint16_t)sizeof(c->tx), &b.pos, MQ_SUBSCRIBE) != 0) {
        return (int)ARKTCP_ERR_MEM;
    }
    if (mq_flush(c, c->tx, b.pos) != ARKTCP_ERR_OK) {
        return (int)ARKTCP_ERR_MEM;
    }
    sub->used = 1u;
    sub->qos = (uint8_t)(qos & 0x03u);
    (void)memcpy(sub->topic, topic, strlen(topic) + 1u);
    return (int)pid;
}

int arktcp_mqtt_shared_subscribe(const char *group, const char *topic,
                                 uint8_t qos)
{
    char full[ARKTCP_CFG_MQTT_TOPIC_MAX];
    size_t gl;
    size_t tl;
    size_t off;

    if (group == NULL || topic == NULL || group[0] == '\0' ||
        topic[0] == '\0') {
        return (int)ARKTCP_ERR_VAL;
    }
    if (strchr(group, '/') != NULL) {
        return (int)ARKTCP_ERR_VAL;   /* 共享订阅组名不能含 / */
    }
    gl = strlen(group);
    tl = strlen(topic);
    /* "$share/" + group + "/" + topic */
    if (7u + gl + 1u + tl >= (size_t)ARKTCP_CFG_MQTT_TOPIC_MAX) {
        return (int)ARKTCP_ERR_VAL;
    }
    memcpy(full, "$share/", 7u);
    memcpy(&full[7], group, gl);
    off = 7u + gl;
    full[off++] = '/';
    memcpy(&full[off], topic, tl);
    full[off + tl] = '\0';
    return arktcp_mqtt_subscribe(full, qos);
}

int arktcp_mqtt_unsubscribe(const char *topic)
{
    mqtt_ctx_t *c = &g_mq;
    mq_buf_t b;
    uint16_t pid;
    mq_sub_t *sub;

    if (c->state != MQ_CONNECTED) {
        return (int)ARKTCP_ERR_CONN;
    }
    if (topic == NULL) {
        return (int)ARKTCP_ERR_VAL;
    }
    pid = mq_alloc_pid(c);
    b.buf = c->tx;
    b.cap = (uint16_t)sizeof(c->tx);
    b.pos = 5u;
    if (mq_u16(&b, pid) != 0) {
        return (int)ARKTCP_ERR_MEM;
    }
#if ARKTCP_CFG_MQTT_V5
    if (c->ver == ARKTCP_MQTT_V5 && mq_props(&b, NULL, 0u) != 0) {
        return (int)ARKTCP_ERR_MEM;
    }
#endif
    if (mq_str(&b, topic) != 0 ||
        mq_finish(c->tx, (uint16_t)sizeof(c->tx), &b.pos, MQ_UNSUBSCRIBE) != 0) {
        return (int)ARKTCP_ERR_MEM;
    }
    if (mq_flush(c, c->tx, b.pos) != ARKTCP_ERR_OK) {
        return (int)ARKTCP_ERR_MEM;
    }
    sub = mq_sub_find(topic);
    if (sub != NULL) {
        sub->used = 0u;
    }
    return (int)pid;
}

int arktcp_mqtt_publish(const char *topic, const void *payload, uint16_t len,
                        uint8_t qos, uint8_t retain)
{
    return arktcp_mqtt_publish_ex(topic, payload, len, qos, retain, NULL);
}

int arktcp_mqtt_publish_ex(const char *topic, const void *payload,
                           uint16_t len, uint8_t qos, uint8_t retain,
                           const arktcp_mqtt_pub_opts_t *opts)
{
    mqtt_ctx_t *c = &g_mq;
    mq_buf_t b;
    uint16_t pid = 0u;
    uint8_t hdr;
    arktcp_err_t e;

    if (c->state != MQ_CONNECTED) {
        return (int)ARKTCP_ERR_CONN;
    }
    if (topic == NULL || (payload == NULL && len > 0u)) {
        return (int)ARKTCP_ERR_VAL;
    }
    qos = (qos > 1u) ? 1u : qos;
    if (c->max_qos != 0u && qos > c->max_qos) {
        qos = c->max_qos;
    }
    if (!c->retain_avail) {
        retain = 0u;
    }
    b.buf = c->tx;
    b.cap = (uint16_t)sizeof(c->tx);
    b.pos = 5u;
    if (mq_str(&b, topic) != 0) {
        return (int)ARKTCP_ERR_MEM;
    }
    if (qos == 1u) {
        pid = mq_alloc_pid(c);
        if (mq_u16(&b, pid) != 0) {
            return (int)ARKTCP_ERR_MEM;
        }
    }
#if ARKTCP_CFG_MQTT_V5
    if (c->ver == ARKTCP_MQTT_V5) {
        uint8_t pr[192];
        mq_buf_t pb;
        int bad = 0;

        pb.buf = pr;
        pb.cap = (uint16_t)sizeof(pr);
        pb.pos = 0u;
        if (opts != NULL) {
            if (opts->topic_alias != 0u) {
                bad |= mq_pu16(&pb, 0x23u, opts->topic_alias);
            }
            if (opts->message_expiry != 0u) {
                bad |= mq_pu32(&pb, 0x02u, opts->message_expiry);
            }
            if (opts->payload_format != 0xFFu && opts->payload_format != 0u) {
                bad |= mq_pu8(&pb, 0x01u, opts->payload_format);
            }
            if (opts->content_type != NULL) {
                bad |= mq_pstr(&pb, 0x03u, opts->content_type);
            }
            if (opts->response_topic != NULL) {
                bad |= mq_pstr(&pb, 0x08u, opts->response_topic);
            }
            if (opts->correlation != NULL && opts->correlation_len > 0u) {
                bad |= mq_pbin(&pb, 0x09u, opts->correlation,
                               opts->correlation_len);
            }
        }
        if (bad != 0 || mq_props(&b, pr, pb.pos) != 0) {
            return (int)ARKTCP_ERR_MEM;
        }
    }
#endif
    if (mq_put(&b, payload, len) != 0) {
        return (int)ARKTCP_ERR_MEM;
    }
    hdr = (uint8_t)(MQ_PUBLISH | (uint8_t)(qos << 1) |
                    (uint8_t)(retain ? 1u : 0u));
    if (mq_finish(c->tx, (uint16_t)sizeof(c->tx), &b.pos, hdr) != 0) {
        return (int)ARKTCP_ERR_MEM;
    }
    if (qos == 1u) {
        uint8_t i;
        for (i = 0; i < ARKTCP_CFG_MQTT_INFLIGHT; i++) {
            if (!g_inflight[i].used) {
                g_inflight[i].used = 1u;
                g_inflight[i].pid = pid;
                g_inflight[i].retries = 0u;
                g_inflight[i].last_ms = arktcp_port_now_ms();
#if ARKTCP_CFG_MQTT_INFLIGHT_BUF > 0
                if (b.pos <= (uint16_t)MQ_RETX_CAP) {
                    (void)memcpy(g_retx[i], c->tx, b.pos);
                    g_inflight[i].len = b.pos;
                } else {
                    g_inflight[i].len = 0u;   /* 超备份缓冲：只等应答 */
                }
#else
                g_inflight[i].len = 0u;
#endif
                break;
            }
        }
    }
    e = mq_flush(c, c->tx, b.pos);
    if (e != ARKTCP_ERR_OK) {
        return (int)e;
    }
    g_mq_stats.pubs_out++;
    return (qos == 1u) ? (int)pid : 0;
}

void arktcp_mqtt_tmr(uint32_t now_ms)
{
    mqtt_ctx_t *c = &g_mq;
    uint8_t i;

    if (c->state == MQ_CONNECTING || c->state == MQ_AWAIT) {
        if ((uint32_t)(now_ms - c->conn_ms) >=
            ARKTCP_CFG_MQTT_CONNECT_TIMEOUT_MS) {
            mq_release(c, ARKTCP_ERR_TIMEOUT, 1);
        }
        return;
    }
    if (c->state != MQ_CONNECTED) {
        return;
    }
    for (i = 0; i < ARKTCP_CFG_MQTT_INFLIGHT; i++) {
        mq_inflight_t *f = &g_inflight[i];
        if (!f->used || f->len == 0u) {
            continue;
        }
        if ((uint32_t)(now_ms - f->last_ms) < ARKTCP_CFG_MQTT_RETRY_MS) {
            continue;
        }
            if (f->retries >= (uint8_t)ARKTCP_CFG_MQTT_MAX_RETRY) {
            mq_release(c, ARKTCP_ERR_TIMEOUT, 1);
            return;
        }
        f->retries = (uint8_t)(f->retries + 1u);
        g_retx[i][0] |= 0x08u;               /* DUP */
        if (mq_flush(c, g_retx[i], f->len) != ARKTCP_ERR_OK) {
            mq_release(c, ARKTCP_ERR_MEM, 1);
            return;
        }
        f->last_ms = now_ms;
        g_mq_stats.retransmits++;
    }
    if (c->keepalive_s > 0u) {
        uint32_t ka = (uint32_t)c->keepalive_s * 1000u;
        if (!c->ping_out) {
            if ((uint32_t)(now_ms - c->last_tx_ms) >= (ka / 2u)) {
                if (mq_send_ping(c) == ARKTCP_ERR_OK) {
                    c->ping_out = 1u;
                    c->ping_ms = now_ms;
                    g_mq_stats.pings++;
                }
            }
        } else if ((uint32_t)(now_ms - c->ping_ms) >= ka) {
            mq_release(c, ARKTCP_ERR_TIMEOUT, 1);
        }
    }
}

void arktcp_mqtt_stats(arktcp_mqtt_stats_t *out)
{
    if (out != NULL) {
        *out = g_mq_stats;
    }
}

uint8_t arktcp_mqtt_version(void)
{
    return (g_mq.state == MQ_IDLE) ? 0u : g_mq.ver;
}

const char *arktcp_mqtt_reason_str(uint8_t rc)
{
    switch (rc) {
    case 0x00u: return "success";
    case 0x10u: return "no matching subscribers";
    case 0x11u: return "no subscription existed";
    case 0x80u: return "unspecified error";
    case 0x81u: return "malformed packet";
    case 0x82u: return "protocol error";
    case 0x83u: return "implementation specific error";
    case 0x84u: return "unsupported protocol version";
    case 0x85u: return "client identifier not valid";
    case 0x86u: return "bad user name or password";
    case 0x87u: return "not authorized";
    case 0x88u: return "server unavailable";
    case 0x89u: return "server busy";
    case 0x8Au: return "banned";
    case 0x8Cu: return "bad authentication method";
    case 0x8Du: return "keep alive timeout";
    case 0x8Eu: return "session taken over";
    case 0x8Fu: return "topic filter invalid";
    case 0x90u: return "topic name invalid";
    case 0x91u: return "packet identifier in use";
    case 0x95u: return "packet too large";
    case 0x97u: return "quota exceeded";
    case 0x99u: return "payload format invalid";
    case 0x9Au: return "retain not supported";
    case 0x9Bu: return "qos not supported";
    case 0x9Eu: return "shared subscriptions not supported";
    default: return "";
    }
}
