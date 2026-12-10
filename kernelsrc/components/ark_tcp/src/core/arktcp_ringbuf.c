/**
* @file arktcp_ringbuf.c
* @brief SPSC 环形缓冲实现（无锁，单写者 + 单读者）。
*/
#include "arktcp_priv.h"
#include "arktcp_ringbuf.h"

#include <string.h>

/* 编译器/CPU 重排屏障：保证索引先读后写配对 */
#if defined(__GNUC__)
#define RB_BARRIER() __asm__ __volatile__("" ::: "memory")
#else
#define RB_BARRIER() do { } while (0)
#endif

arktcp_err_t arktcp_ringbuf_init(arktcp_ringbuf_t *rb, uint8_t *buf,
                                 uint32_t size)
{
    if (rb == NULL || buf == NULL || size < 2u ||
        (size & (size - 1u)) != 0u) {
        return ARKTCP_ERR_VAL;
    }
    rb->buf = buf;
    rb->size = size;
    rb->head = 0u;
    rb->tail = 0u;
#if ARKTCP_CFG_RINGBUF_STATS
    rb->push_drop = 0u;
#endif
    return ARKTCP_ERR_OK;
}

uint32_t arktcp_ringbuf_free(const arktcp_ringbuf_t *rb)
{
    uint32_t head;
    uint32_t tail;

    if (rb == NULL || rb->buf == NULL) {
        return 0u;
    }
    RB_BARRIER();
    head = rb->head;
    tail = rb->tail;
    RB_BARRIER();
    return rb->size - (head - tail);
}

uint32_t arktcp_ringbuf_used(const arktcp_ringbuf_t *rb)
{
    uint32_t head;
    uint32_t tail;

    if (rb == NULL || rb->buf == NULL) {
        return 0u;
    }
    RB_BARRIER();
    head = rb->head;
    tail = rb->tail;
    RB_BARRIER();
    return head - tail;
}

uint32_t arktcp_ringbuf_write(arktcp_ringbuf_t *rb, const void *src,
                              uint32_t len)
{
    const uint8_t *s = (const uint8_t *)src;
    uint32_t head;
    uint32_t tail;
    uint32_t space;
    uint32_t first;
    uint32_t n;

    if (rb == NULL || rb->buf == NULL || src == NULL || len == 0u) {
        return 0u;
    }
    head = rb->head;
    RB_BARRIER();
    tail = rb->tail;
    space = rb->size - (head - tail);
    if (len > space) {
        len = space;
    }
    if (len == 0u) {
        return 0u;
    }
    first = rb->size - (head & (rb->size - 1u));
    if (first > len) {
        first = len;
    }
    memcpy(&rb->buf[head & (rb->size - 1u)], s, first);
    n = first;
    if (len > first) {
        memcpy(rb->buf, s + first, len - first);
        n = len;
    }
    RB_BARRIER();
    rb->head = head + n;              /* 最后更新 head，保证数据先行 */
    return n;
}

uint32_t arktcp_ringbuf_read(arktcp_ringbuf_t *rb, void *dst, uint32_t len)
{
    uint8_t *d = (uint8_t *)dst;
    uint32_t head;
    uint32_t tail;
    uint32_t used;
    uint32_t first;
    uint32_t n;

    if (rb == NULL || rb->buf == NULL || dst == NULL || len == 0u) {
        return 0u;
    }
    tail = rb->tail;
    RB_BARRIER();
    head = rb->head;
    used = head - tail;
    if (len > used) {
        len = used;
    }
    if (len == 0u) {
        return 0u;
    }
    first = rb->size - (tail & (rb->size - 1u));
    if (first > len) {
        first = len;
    }
    memcpy(d, &rb->buf[tail & (rb->size - 1u)], first);
    n = first;
    if (len > first) {
        memcpy(d + first, rb->buf, len - first);
        n = len;
    }
    RB_BARRIER();
    rb->tail = tail + n;
    return n;
}

uint32_t arktcp_frame_push(arktcp_ringbuf_t *rb, const void *frame,
                           uint16_t len)
{
    uint8_t hdr[2];
    uint32_t need;
    uint32_t head;
    uint32_t tail;

    if (rb == NULL || frame == NULL || len == 0u) {
        return 0u;
    }
    need = (uint32_t)len + 2u;
    if (need > rb->size) {
        return 0u;
    }
    head = rb->head;
    tail = rb->tail;
    if ((uint32_t)(rb->size - (head - tail)) < need) {
#if ARKTCP_CFG_RINGBUF_STATS
        rb->push_drop++;
#endif
        return 0u;                    /* 整帧丢弃，绝不写半帧 */
    }
    hdr[0] = (uint8_t)(len >> 8);
    hdr[1] = (uint8_t)(len & 0xFFu);
    (void)arktcp_ringbuf_write(rb, hdr, 2u);
    (void)arktcp_ringbuf_write(rb, frame, len);
    return len;
}

int arktcp_frame_pop(arktcp_ringbuf_t *rb, void *dst, uint16_t *len)
{
    uint8_t hdr[2];
    uint16_t flen;
    uint32_t avail;

    if (rb == NULL || dst == NULL || len == NULL) {
        return 0;
    }
    avail = arktcp_ringbuf_used(rb);
    if (avail < 2u) {
        return 0;
    }
    if (arktcp_ringbuf_read(rb, hdr, 2u) != 2u) {
        return 0;
    }
    flen = (uint16_t)(((uint16_t)hdr[0] << 8) | hdr[1]);
    if (arktcp_ringbuf_used(rb) < flen) {
        /* 数据不完整：说明被破坏，丢弃头部避免死循环 */
        *len = 0u;
        return -1;
    }
    if (flen > *len) {
        /* 调用方缓冲不够：整帧丢弃 */
        uint8_t scratch[32];
        uint16_t left = flen;
        while (left > 0u) {
            uint32_t chunk = (left > sizeof(scratch)) ?
                             (uint32_t)sizeof(scratch) : left;
            (void)arktcp_ringbuf_read(rb, scratch, chunk);
            left = (uint16_t)(left - chunk);
        }
        *len = 0u;
        return -1;
    }
    if (arktcp_ringbuf_read(rb, dst, flen) != flen) {
        *len = 0u;
        return -1;
    }
    *len = flen;
    return 1;
}
