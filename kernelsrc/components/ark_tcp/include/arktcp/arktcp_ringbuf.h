/**
* @file arktcp_ringbuf.h
* @brief 单生产者/单消费者（SPSC）环形缓冲，供驱动把 ISR 收到的帧
*        安全地转交给协议栈上下文。
*
* 约束：
*   - 容量必须是 2 的幂（用于掩码取模，避免除法）；
*   - 只允许一个生产者（ISR）和一个消费者（arktcp_poll 上下文）；
*   - 不关中断、不加锁：依赖 head/tail 单写者语义与编译器屏障；
*   - 定长帧接口在空间不足时整帧丢弃并返回 0，绝不产生半帧。
*
* 用法（裸机）：
*   static uint8_t rxmem[4096];
*   static arktcp_ringbuf_t rx;
*   arktcp_ringbuf_init(&rx, rxmem, sizeof(rxmem));
*   // ISR：ether_irq() { arktcp_frame_push(&rx, buf, len); }
*   // 主循环：while (arktcp_frame_pop(&rx, buf, sizeof(buf), &len)) input(...);
*/
#ifndef ARKTCP_RINGBUF_H
#define ARKTCP_RINGBUF_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *buf;
    uint32_t size;              /**< 必须是 2 的幂 */
    volatile uint32_t head;     /**< 生产者写 */
    volatile uint32_t tail;     /**< 消费者写 */
#if ARKTCP_CFG_RINGBUF_STATS
    volatile uint32_t push_drop;
#endif
} arktcp_ringbuf_t;

/** 初始化。size 不是 2 的幂或 buf 为 NULL 返回 ERR_VAL。 */
arktcp_err_t arktcp_ringbuf_init(arktcp_ringbuf_t *rb, uint8_t *buf,
                                 uint32_t size);

/** 可写字节数（消费者视角）。 */
uint32_t arktcp_ringbuf_free(const arktcp_ringbuf_t *rb);

/** 可读字节数（生产者视角）。 */
uint32_t arktcp_ringbuf_used(const arktcp_ringbuf_t *rb);

/** 写入字节流，返回实际写入字节数（可能少于 len）。 */
uint32_t arktcp_ringbuf_write(arktcp_ringbuf_t *rb, const void *src,
                              uint32_t len);

/** 读取字节流，返回实际读出字节数。 */
uint32_t arktcp_ringbuf_read(arktcp_ringbuf_t *rb, void *dst, uint32_t len);

/** 压入一整帧（2 字节长度前缀 + 数据）。空间不足时整帧丢弃返回 0。 */
uint32_t arktcp_frame_push(arktcp_ringbuf_t *rb, const void *frame,
                           uint16_t len);

/** 弹出一整帧。*len 输入为缓冲区容量，输出为帧长。
 *  成功返回 1；无帧返回 0；缓冲区过小则丢弃该帧并返回 -1。 */
int arktcp_frame_pop(arktcp_ringbuf_t *rb, void *dst, uint16_t *len);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_RINGBUF_H */
