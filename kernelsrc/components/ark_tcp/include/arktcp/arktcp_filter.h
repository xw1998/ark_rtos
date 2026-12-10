/**
* @file arktcp_filter.h
* @brief 入口/出口报文过滤钩子（ACL 挂载点）。
*
* 设计要点：
*   - 钩子在 netif 层统一调用：入口在 MAC/长度校验之后、协议分发之前；
*     出口在以太网头写完后、交给驱动（或发送队列）之前。因此钩子看到的是
*     完整帧（含以太网头，入口已剥 802.1Q 时仍保留原始帧视图）。
*   - 钩子按注册顺序串行执行，任一返回 0 即丢弃并计入
*     `netif->stats.rx_filtered / tx_filtered`，其余钩子不再调用。
*   - 只有静态槽位，不分配内存、不加锁；注册/清除必须在协议栈执行上下文
*     中调用（与其它 arktcp_* 调用同一上下文）。
*   - 开关 `ARKTCP_CFG_FILTER`（默认 1）；关闭后 `arktcp_filter_run()` 恒放行。
*/
#ifndef ARKTCP_FILTER_H
#define ARKTCP_FILTER_H

#include "arktcp_types.h"
#include "arktcp_netif.h"
#include "arktcp_pbuf.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 方向：入站 / 出站 */
#define ARKTCP_FILTER_IN  0u
#define ARKTCP_FILTER_OUT 1u

/** 过滤回调。
 *  @param arg    注册时传入的私有指针
 *  @param netif  报文所在网卡
 *  @param p      完整帧（p->payload 指向以太网头）；只读，不得修改/释放
 *  @param dir    ARKTCP_FILTER_IN / _OUT
 *  @return 1 = 放行，0 = 丢弃
 */
typedef int (*arktcp_filter_fn)(void *arg, arktcp_netif_t *netif,
                                arktcp_pbuf_t *p, uint8_t dir);

#if ARKTCP_CFG_FILTER

/** 注册一个过滤钩子（两个方向都生效，按 dir 自行区分）。 */
arktcp_err_t arktcp_filter_add(arktcp_filter_fn fn, void *arg);

/** 清除全部钩子（初始化时也会自动清空）。 */
void arktcp_filter_clear(void);

/** 当前已注册钩子数。 */
uint8_t arktcp_filter_count(void);

/** 执行钩子链：返回 1 放行、0 丢弃。内部使用，netif 层调用。 */
int arktcp_filter_run(arktcp_netif_t *netif, arktcp_pbuf_t *p, uint8_t dir);

#else /* !ARKTCP_CFG_FILTER */

static inline arktcp_err_t arktcp_filter_add(arktcp_filter_fn fn, void *arg)
{
    ARKTCP_UNUSED(fn);
    ARKTCP_UNUSED(arg);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline void arktcp_filter_clear(void)
{
}

static inline uint8_t arktcp_filter_count(void)
{
    return 0;
}

static inline int arktcp_filter_run(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                    uint8_t dir)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(p);
    ARKTCP_UNUSED(dir);
    return 1;
}

#endif /* ARKTCP_CFG_FILTER */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_FILTER_H */
