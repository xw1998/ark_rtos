/**
* @file linux/of.h
* @brief Linux 驱动 shim：设备树属性读取（自研）
* @details 驱动写 `of_match_table` / `of_property_read_u32(np, "reg", &v)`。
*          Ark 在 MCU 档没有 FDT blob（板级用 const C 表，见 docs/设备树.md），
*          所以这里的 `struct device_node` 是**静态节点**：板级用
*          `ARK_LDRV_PROP_U32()` 把属性表写死在 C 里，总线把节点挂到
*          platform_device 上。语义与 Linux 一致：
*            - 属性不存在 → -EINVAL（Linux 是 -EINVAL）；
*            - 长度不足 → -EOVERFLOW（Linux 是 -EOVERFLOW）；
*            - `of_match_device()` 按 compatible 精确匹配，name 只在
*              compatible 缺省时参与（与 Linux 相同）。
*
*          边界：没有 phandle / `__symbols__` / 子节点遍历；`of_property_read_u32`
*          只支持 1 个 cell。LA64 板若开 `ARKRTOS_USE_FDT`，将来可以由一个
*          桥把解析出的 blob 填成同样的 C 表，驱动一行不改。
*/
#ifndef _LINUX_OF_H
#define _LINUX_OF_H

#include <linux/types.h>

#define OF_MAX_PROPS        8
#define OF_MAX_NODES        8
#define OF_PROP_NAME_MAX    24
#define OF_COMPAT_MAX       48

struct ldrv_property {
    const char *name;
    u32         len;      /* 字节数 */
    const void *value;
};

struct device_node {
    const char                *name;       /* 节点名，如 "gpio@209c000" */
    const char                *compatible;  /* **单个**兼容串，如 "fsl,imx6ul-gpio"。
                                              * 本层不做 Linux 那种"一个节点多个兼容串"的
                                              * 列表（字段只有一个指针，且逗号是
                                              * vendor,device 的内部分隔符，不可当列表分隔）；
                                              * 需要多兼容时在驱动侧写多条 of_device_id。 */
    const struct ldrv_property *props;
    u32                        nprops;
    u32                        id;          /* 总线分配，0 = 未挂上 */
};

struct of_device_id {
    char        name[OF_PROP_NAME_MAX];
    const char *compatible;
    const void *data;
};

/* 板级写死属性表用的宏：值必须是编译期常量，且按 4 字节对齐存放。 */
#define ARK_LDRV_PROP_U32(nm, val) { (nm), 4u, &(const u32){ (val) } }
#define ARK_LDRV_PROP_END          { 0, 0u, 0 }

int of_property_read_u32(const struct device_node *np, const char *propname,
                         u32 *out_value);
int of_property_read_u32_index(const struct device_node *np, const char *propname,
                               u32 index, u32 *out_value);
bool of_property_read_bool(const struct device_node *np, const char *propname);
const char *of_node_full_name(const struct device_node *np);

/* 与 Linux 的关系：Linux 返回 `const struct of_device_id *`；这里同样返回指针，
 * 没匹配返回 NULL。`data` 字段原样带回，驱动可用它区分兼容串。 */
const struct of_device_id *of_match_device(const struct of_device_id *matches,
                                           const struct device_node *np);

#define of_match_ptr(x) (x)

#endif /* _LINUX_OF_H */
