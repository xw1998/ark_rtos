/**
* @file arktcp_pbuf.c
* @brief pbuf 池与 RAM 堆实现。
*
* RAM 堆是带边界标记的首次适配分配器：
*   [4 字节头：size|used][payload ...][4 字节尾：size]
* 释放时与前后空闲块合并，避免长时间运行后碎片化到不可用。
* 没有 malloc 的隐式失败路径，分配失败一律返回 NULL。
*/
#include "arktcp_pbuf.h"
#include "arktcp_cfg.h"
#include "arktcp_priv.h"

#include <string.h>

#if ARKTCP_CFG_USE_STDLIB_MALLOC
#include <stdlib.h>
#endif

/* ================================================================ */
/* 固定池                                                           */
/* ================================================================ */
typedef struct {
    arktcp_pbuf_t p;
    uint8_t data[ARKTCP_CFG_PBUF_POOL_SIZE];
} arktcp_pool_blk_t;

static arktcp_pool_blk_t g_pool[ARKTCP_CFG_PBUF_POOL_NUM];
static arktcp_pbuf_t *g_pool_free_list = NULL;
static int g_pool_ready = 0;

static uint32_t g_pool_used = 0;
static uint32_t g_pool_peak = 0;
static uint32_t g_pool_fail = 0;

/* ================================================================ */
/* RAM 堆                                                           */
/* ================================================================ */
#if !ARKTCP_CFG_USE_STDLIB_MALLOC
#define ARKTCP_RAM_ALIGN 8u
#define ARKTCP_RAM_MIN_BLK 24u

#if (ARKTCP_CFG_RAM_POOL_SIZE % ARKTCP_RAM_ALIGN) != 0
#error "ARKTCP_CFG_RAM_POOL_SIZE must be a multiple of 8"
#endif

static union {
    uint64_t align;
    uint8_t bytes[ARKTCP_CFG_RAM_POOL_SIZE];
} g_ram_pool;
#endif

static uint32_t g_ram_used = 0;
static uint32_t g_ram_peak = 0;
static uint32_t g_ram_fail = 0;

#define RAM_BLK_HDR 4u
#define RAM_BLK_FTR 4u

static uint32_t ram_rd32(const uint8_t *p)
{
    uint32_t v;
    ARKTCP_CFG_MEMCPY(&v, p, 4);
    return v;
}

static void ram_wr32(uint8_t *p, uint32_t v)
{
    ARKTCP_CFG_MEMCPY(p, &v, 4);
}

#if !ARKTCP_CFG_USE_STDLIB_MALLOC
static void ram_init(void)
{
    uint32_t total = ARKTCP_CFG_RAM_POOL_SIZE;
    ram_wr32(&g_ram_pool.bytes[0], total);              /* 头：size，低位置 0 表示空闲 */
    ram_wr32(&g_ram_pool.bytes[total - RAM_BLK_FTR], total); /* 尾 */
}

static void *ram_alloc(uint32_t len)
{
    uint32_t need;
    uint32_t off = 0;
    uint8_t *base = g_ram_pool.bytes;

    if (len == 0u || len > ARKTCP_CFG_RAM_POOL_SIZE) {
        g_ram_fail++;
        return NULL;
    }
    need = (len + RAM_BLK_HDR + RAM_BLK_FTR + (ARKTCP_RAM_ALIGN - 1u)) &
           ~(ARKTCP_RAM_ALIGN - 1u);
    if (need < ARKTCP_RAM_MIN_BLK) {
        need = ARKTCP_RAM_MIN_BLK;
    }

    while (off < ARKTCP_CFG_RAM_POOL_SIZE) {
        uint32_t hdr = ram_rd32(&base[off]);
        uint32_t sz = hdr & ~1u;
        if (sz < ARKTCP_RAM_MIN_BLK || off + sz > ARKTCP_CFG_RAM_POOL_SIZE) {
            break; /* 堆损坏：宁可失败也不越界 */
        }
        if ((hdr & 1u) == 0u && sz >= need) {
            uint32_t rest = sz - need;
            if (rest >= ARKTCP_RAM_MIN_BLK) {
                /* 拆分：后半段成为新的空闲块 */
                ram_wr32(&base[off], need | 1u);
                ram_wr32(&base[off + need - RAM_BLK_FTR], need);
                ram_wr32(&base[off + need], rest);
                ram_wr32(&base[off + sz - RAM_BLK_FTR], rest);
                sz = need;
            } else {
                ram_wr32(&base[off], sz | 1u);
            }
            g_ram_used += sz;
            if (g_ram_used > g_ram_peak) {
                g_ram_peak = g_ram_used;
            }
            return &base[off + RAM_BLK_HDR];
        }
        off += sz;
    }
    g_ram_fail++;
    return NULL;
}

static void ram_free(void *ptr)
{
    uint8_t *base = g_ram_pool.bytes;
    uint8_t *p = (uint8_t *)ptr;
    uint32_t off;
    uint32_t sz;
    uint32_t hdr;

    if (ptr == NULL) {
        return;
    }
    if (p < base + RAM_BLK_HDR || p >= base + ARKTCP_CFG_RAM_POOL_SIZE) {
        return; /* 非法指针：直接忽略，避免破坏堆 */
    }
    off = (uint32_t)(p - base) - RAM_BLK_HDR;
    hdr = ram_rd32(&base[off]);
    sz = hdr & ~1u;
    if ((hdr & 1u) == 0u || off + sz > ARKTCP_CFG_RAM_POOL_SIZE) {
        return;
    }
    g_ram_used -= sz;
    ram_wr32(&base[off], sz); /* 标记空闲 */

    /* 向后合并 */
    if (off + sz < ARKTCP_CFG_RAM_POOL_SIZE) {
        uint32_t nh = ram_rd32(&base[off + sz]);
        if ((nh & 1u) == 0u) {
            uint32_t nsz = nh & ~1u;
            if (nsz >= ARKTCP_RAM_MIN_BLK && off + sz + nsz <= ARKTCP_CFG_RAM_POOL_SIZE) {
                sz += nsz;
                ram_wr32(&base[off], sz);
                ram_wr32(&base[off + sz - RAM_BLK_FTR], sz);
            }
        }
    }
    /* 向前合并 */
    if (off >= ARKTCP_RAM_MIN_BLK) {
        uint32_t psz = ram_rd32(&base[off - RAM_BLK_FTR]);
        if (psz >= ARKTCP_RAM_MIN_BLK && off >= psz) {
            uint32_t poff = off - psz;
            uint32_t ph = ram_rd32(&base[poff]);
            if ((ph & 1u) == 0u && (ph & ~1u) == psz) {
                sz += psz;
                ram_wr32(&base[poff], sz);
                ram_wr32(&base[poff + sz - RAM_BLK_FTR], sz);
            }
        }
    }
}
#else /* ARKTCP_CFG_USE_STDLIB_MALLOC */
static void ram_init(void) { }
static void *ram_alloc(uint32_t len) { return malloc((size_t)len); }
static void ram_free(void *ptr) { free(ptr); }
#endif

/* ================================================================ */
/* 初始化                                                           */
/* ================================================================ */
arktcp_err_t arktcp_pbuf_init(void)
{
    uint32_t i;

    if (g_pool_ready) {
        return ARKTCP_ERR_OK;
    }
    g_pool_free_list = NULL;
    for (i = ARKTCP_CFG_PBUF_POOL_NUM; i > 0u; i--) {
        arktcp_pool_blk_t *b = &g_pool[i - 1u];
        b->p.next = g_pool_free_list;
        b->p.payload = b->data;
        b->p.base = b->data;
        b->p.len = 0;
        b->p.tot_len = 0;
        b->p.size = ARKTCP_CFG_PBUF_POOL_SIZE;
        b->p.type = ARKTCP_PBUF_POOL;
        b->p.flags = 0;
        g_pool_free_list = &b->p;
    }
    g_pool_used = 0;
    g_pool_peak = 0;
    g_pool_fail = 0;
    g_ram_used = 0;
    g_ram_peak = 0;
    g_ram_fail = 0;
    ram_init();
    g_pool_ready = 1;
    return ARKTCP_ERR_OK;
}

/* ================================================================ */
/* 分配与释放                                                       */
/* ================================================================ */
arktcp_pbuf_t *arktcp_pbuf_alloc_pool_hdr(uint16_t headroom)
{
    arktcp_pbuf_t *p;

    if (!g_pool_ready) {
        arktcp_pbuf_init();
    }
    if (headroom >= ARKTCP_CFG_PBUF_POOL_SIZE) {
        g_pool_fail++;
        return NULL;
    }
    if (g_pool_free_list == NULL) {
        g_pool_fail++;
        return NULL;
    }
    p = g_pool_free_list;
    g_pool_free_list = p->next;
    p->next = NULL;
    p->base = ((arktcp_pool_blk_t *)p)->data;
    p->payload = p->base + headroom;
    p->len = 0;
    p->tot_len = 0;
    p->size = (uint16_t)(ARKTCP_CFG_PBUF_POOL_SIZE - headroom);
    p->type = ARKTCP_PBUF_POOL;
    p->flags = 0;
    g_pool_used++;
    if (g_pool_used > g_pool_peak) {
        g_pool_peak = g_pool_used;
    }
    return p;
}

arktcp_pbuf_t *arktcp_pbuf_alloc_pool(void)
{
    return arktcp_pbuf_alloc_pool_hdr(0);
}

arktcp_pbuf_t *arktcp_pbuf_alloc_ram_hdr(uint16_t len, uint16_t headroom)
{
    uint32_t total;
    uint8_t *mem;
    arktcp_pbuf_t *p;

    if (!g_pool_ready) {
        arktcp_pbuf_init();
    }
    total = (uint32_t)sizeof(arktcp_pbuf_t) + (uint32_t)headroom + (uint32_t)len;
    if (total < len) {
        g_ram_fail++;
        return NULL;
    }
    mem = (uint8_t *)ram_alloc(total);
    if (mem == NULL) {
        return NULL;
    }
    p = (arktcp_pbuf_t *)mem;
    p->next = NULL;
    p->base = mem + sizeof(arktcp_pbuf_t);
    p->payload = p->base + headroom;
    p->len = len;
    p->tot_len = len;
    p->size = len;
    p->type = ARKTCP_PBUF_RAM;
    p->flags = 0;
    return p;
}

arktcp_pbuf_t *arktcp_pbuf_alloc_ram(uint16_t len)
{
    return arktcp_pbuf_alloc_ram_hdr(len, 0);
}

void arktcp_pbuf_free(arktcp_pbuf_t *p)
{
    while (p != NULL) {
        arktcp_pbuf_t *next = p->next;
        if (p->type == ARKTCP_PBUF_POOL) {
            if (g_pool_used > 0u) {
                g_pool_used--;
            }
            p->next = g_pool_free_list;
            p->payload = ((arktcp_pool_blk_t *)p)->data;
            p->base = p->payload;
            p->len = 0;
            p->tot_len = 0;
            p->size = ARKTCP_CFG_PBUF_POOL_SIZE;
            g_pool_free_list = p;
        } else {
            ram_free(p);
        }
        p = next;
    }
}

/* ================================================================ */
/* 链操作                                                           */
/* ================================================================ */
static void pbuf_update_totlen(arktcp_pbuf_t *p)
{
    uint32_t total = 0;
    uint32_t prefix = 0;
    arktcp_pbuf_t *q;

    for (q = p; q != NULL; q = q->next) {
        total += q->len;
    }
    for (q = p; q != NULL; q = q->next) {
        uint32_t rest = total - prefix;
        q->tot_len = (uint16_t)(rest > 0xFFFFu ? 0xFFFFu : rest);
        prefix += q->len;
    }
}

uint16_t arktcp_pbuf_totlen(const arktcp_pbuf_t *p)
{
    return p ? p->tot_len : 0u;
}

arktcp_pbuf_t *arktcp_pbuf_cat(arktcp_pbuf_t *p, arktcp_pbuf_t *q)
{
    arktcp_pbuf_t *t;

    if (p == NULL) {
        return q;
    }
    if (q == NULL) {
        return p;
    }
    t = p;
    while (t->next != NULL) {
        t = t->next;
    }
    t->next = q;
    pbuf_update_totlen(p);
    return p;
}

arktcp_pbuf_t *arktcp_pbuf_chain_alloc(arktcp_pbuf_t *p)
{
    arktcp_pbuf_t *n = arktcp_pbuf_alloc_pool();
    if (n == NULL) {
        return NULL;
    }
    if (p == NULL) {
        return n;
    }
    return arktcp_pbuf_cat(p, n);
}

uint16_t arktcp_pbuf_copy_partial(const arktcp_pbuf_t *p, void *dst,
                                  uint16_t len, uint16_t offset)
{
    uint8_t *out = (uint8_t *)dst;
    const arktcp_pbuf_t *q = p;
    uint32_t skip = offset;
    uint16_t copied = 0;

    while (q != NULL && copied < len) {
        if (skip >= q->len) {
            skip -= q->len;
            q = q->next;
            continue;
        }
        {
            uint16_t avail = (uint16_t)(q->len - skip);
            uint16_t n = (uint16_t)((len - copied) < avail ? (len - copied) : avail);
            ARKTCP_CFG_MEMCPY(out + copied, q->payload + skip, n);
            copied = (uint16_t)(copied + n);
            skip = 0;
        }
        q = q->next;
    }
    return copied;
}

uint16_t arktcp_pbuf_copy_to(arktcp_pbuf_t *p, uint16_t offset,
                             const void *src, uint16_t len)
{
    const uint8_t *in = (const uint8_t *)src;
    arktcp_pbuf_t *q = p;
    uint32_t skip = offset;
    uint16_t copied = 0;

    while (q != NULL && copied < len) {
        if (skip >= q->len) {
            skip -= q->len;
            q = q->next;
            continue;
        }
        {
            uint16_t avail = (uint16_t)(q->len - skip);
            uint16_t n = (uint16_t)((len - copied) < avail ? (len - copied) : avail);
            ARKTCP_CFG_MEMCPY(q->payload + skip, in + copied, n);
            copied = (uint16_t)(copied + n);
            skip = 0;
        }
        q = q->next;
    }
    return copied;
}

arktcp_err_t arktcp_pbuf_header(arktcp_pbuf_t *p, int16_t increment)
{
    if (p == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (increment == 0) {
        return ARKTCP_ERR_OK;
    }
    if (increment > 0) {
        /* 剥掉头部 */
        if ((uint16_t)increment > p->len) {
            return ARKTCP_ERR_BUF;
        }
        p->payload += increment;
        p->len = (uint16_t)(p->len - (uint16_t)increment);
        p->tot_len = (uint16_t)(p->tot_len - (uint16_t)increment);
        /* size 是本块底层容量，不随 payload 前移而改变 */
        return ARKTCP_ERR_OK;
    }
    /* 预留头部 */
    {
        uint16_t need = (uint16_t)(-increment);
        if (p->payload < p->base + need) {
            return ARKTCP_ERR_BUF;
        }
        p->payload -= need;
        p->len = (uint16_t)(p->len + need);
        p->tot_len = (uint16_t)(p->tot_len + need);
    }
    return ARKTCP_ERR_OK;
}

uint16_t arktcp_pbuf_append(arktcp_pbuf_t *p, const void *src, uint16_t len)
{
    uint16_t space;
    uint16_t n;
    uint32_t off;
    uint32_t used;

    if (p == NULL || src == NULL || len == 0u) {
        return 0u;
    }
    /* size 是相对 base 的底层容量；已消耗 headroom 必须计入，否则越界。 */
    off = (uint32_t)(p->payload - p->base);
    used = off + (uint32_t)p->len;
    space = (used >= (uint32_t)p->size) ? 0u
                                        : (uint16_t)((uint32_t)p->size - used);
    n = (len < space) ? len : space;
    if (n > 0u) {
        ARKTCP_CFG_MEMCPY(p->payload + p->len, src, n);
        p->len = (uint16_t)(p->len + n);
        p->tot_len = (uint16_t)(p->tot_len + n);
    }
    return n;
}

void arktcp_pbuf_realloc(arktcp_pbuf_t *p, uint16_t new_len)
{
    uint32_t rem;
    arktcp_pbuf_t *q;
    arktcp_pbuf_t *prev = NULL;

    if (p == NULL || new_len >= p->tot_len) {
        return;
    }
    rem = new_len;
    q = p;
    while (q != NULL) {
        arktcp_pbuf_t *rest;
        if (rem == 0u) {
            if (prev != NULL) {
                prev->next = NULL;
                arktcp_pbuf_free(q);
            } else {
                q->len = 0;
                q->tot_len = 0;
            }
            break;
        }
        if (rem < q->len) {
            q->len = (uint16_t)rem;
            rest = q->next;
            q->next = NULL;
            arktcp_pbuf_free(rest);
            break;
        }
        rem -= q->len;
        prev = q;
        q = q->next;
    }
    pbuf_update_totlen(p);
}

const uint8_t *arktcp_pbuf_get_contiguous(const arktcp_pbuf_t *p,
                                          uint16_t offset, uint16_t *avail)
{
    const arktcp_pbuf_t *q = p;
    uint32_t skip = offset;

    while (q != NULL) {
        if (skip >= q->len) {
            skip -= q->len;
            q = q->next;
            continue;
        }
        if (avail != NULL) {
            *avail = (uint16_t)(q->len - skip);
        }
        return q->payload + skip;
    }
    if (avail != NULL) {
        *avail = 0;
    }
    return NULL;
}

arktcp_pbuf_t *arktcp_pbuf_clone(const arktcp_pbuf_t *p)
{
    arktcp_pbuf_t *head = NULL;
    arktcp_pbuf_t *tail = NULL;
    const arktcp_pbuf_t *q;
    uint32_t total = 0;

    for (q = p; q != NULL; q = q->next) {
        total += q->len;
    }
    if (total <= ARKTCP_CFG_PBUF_POOL_SIZE) {
        head = arktcp_pbuf_alloc_pool();
        if (head != NULL) {
            head->len = 0;
            head->tot_len = 0;
            for (q = p; q != NULL; q = q->next) {
                arktcp_pbuf_append(head, q->payload, q->len);
            }
            head->tot_len = head->len;
        }
        return head;
    }
    /* 大于一块：逐段复制成链 */
    for (q = p; q != NULL; q = q->next) {
        arktcp_pbuf_t *n = arktcp_pbuf_alloc_pool();
        if (n == NULL) {
            arktcp_pbuf_free(head);
            return NULL;
        }
        if (n->size < q->len) {
            arktcp_pbuf_free(n);
            arktcp_pbuf_free(head);
            return NULL;
        }
        arktcp_pbuf_append(n, q->payload, q->len);
        if (head == NULL) {
            head = n;
            tail = n;
        } else {
            tail->next = n;
            tail = n;
        }
    }
    if (head != NULL) {
        pbuf_update_totlen(head);
    }
    return head;
}

void arktcp_pbuf_stats(arktcp_pbuf_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    out->pool_used = g_pool_used;
    out->pool_peak = g_pool_peak;
    out->pool_fail = g_pool_fail;
    out->ram_used = g_ram_used;
    out->ram_peak = g_ram_peak;
    out->ram_fail = g_ram_fail;
}
