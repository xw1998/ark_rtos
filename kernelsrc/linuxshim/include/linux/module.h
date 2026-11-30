/**
* @file linux/module.h
* @brief Linux 驱动 shim：模块元信息（自研）
* @details 全部是编译期空宏/静态常量，只为让驱动源码原样编过：Ark 的驱动
*          随内核一起编译（或作为 SDK 独立固件），没有可加载模块、没有
*          vermagic、没有符号导出表。
*/
#ifndef _LINUX_MODULE_H
#define _LINUX_MODULE_H

#include <linux/types.h>

#define MODULE_LICENSE(x)               static const char __module_license[] __attribute__((unused)) = x
#define MODULE_AUTHOR(x)                static const char __module_author[] __attribute__((unused)) = x
#define MODULE_DESCRIPTION(x)           static const char __module_desc[] __attribute__((unused)) = x
#define MODULE_VERSION(x)               static const char __module_version[] __attribute__((unused)) = x
#define MODULE_ALIAS(x)                 static const char __module_alias[] __attribute__((unused)) = x
#define MODULE_DEVICE_TABLE(type, name) static const void *__module_table_##name[] __attribute__((unused)) = { (const void *)&(name) }
#define EXPORT_SYMBOL(x)                extern int __arkrtos_ldrv_unused_symbol_##x
#define EXPORT_SYMBOL_GPL(x)            EXPORT_SYMBOL(x)
#define THIS_MODULE                     ((void *)0)

#endif /* _LINUX_MODULE_H */
