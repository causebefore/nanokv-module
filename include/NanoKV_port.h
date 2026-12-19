/**
 * @file NanoKV_port.h
 * @brief NanoKV移植层接口
 * @note Flash配置和初始化函数声明
 */

#ifndef __NANOKV_PORT_H
#define __NANOKV_PORT_H

#include "NanoKV.h"

/* STM32F407 示例默认保留后两个扇区给 NanoLog。其他布局由板级构建参数指定。 */
#ifndef NKV_FLASH_BASE
    #define NKV_FLASH_BASE 0x08080000u
#endif
#ifndef NKV_SECTOR_SIZE
    #define NKV_SECTOR_SIZE (128u * 1024u)
#endif
#ifndef NKV_SECTOR_COUNT
    #define NKV_SECTOR_COUNT 2u
#endif
#ifndef NKV_FLASH_ALIGN
    #define NKV_FLASH_ALIGN 4u
#endif
#ifndef NKV_PORT_EXTERNAL_FLASH
    #define NKV_PORT_EXTERNAL_FLASH 0
#endif
#ifndef NKV_PORT_STM32F407_HAL
    #define NKV_PORT_STM32F407_HAL 0
#endif

/* 仅示例布局自动提供配套分区，其他板型由应用显式配置 nlog_init。 */
#if NKV_FLASH_BASE == 0x08080000u && NKV_SECTOR_SIZE == (128u * 1024u) && NKV_SECTOR_COUNT == 2u &&                    \
    NKV_FLASH_ALIGN == 4u
    #define NLOG_FLASH_BASE   0x080C0000u
    #define NLOG_SECTOR_COUNT 2u
#elif NKV_PORT_STM32F407_HAL
    #error "The STM32F407 HAL example requires sectors 8-11 and 4-byte programming"
#endif
#if NKV_PORT_EXTERNAL_FLASH && NKV_PORT_STM32F407_HAL
    #error "Select either an external Flash driver or the STM32F407 HAL driver"
#endif

#ifdef __cplusplus
extern "C"
{
#endif

#if NKV_PORT_EXTERNAL_FLASH
    /* 由板级驱动或桌面模拟器提供，地址为绝对字节地址。 */
    int nkv_port_read(uint32_t addr, uint8_t* buf, uint32_t len);
    int nkv_port_write(uint32_t addr, const uint8_t* buf, uint32_t len);
    int nkv_port_erase(uint32_t addr);
#elif !NKV_PORT_STM32F407_HAL
/* 在初始化之前绑定驱动，KV 与日志可复用同一组回调。 */
void nkv_port_bind(nkv_read_fn read, nkv_write_fn write, nkv_erase_fn erase);
#endif
#if defined(NLOG_FLASH_BASE)
    nkv_flash_ops_t nkv_port_log_ops(void);
#endif

    /* 初始化函数 */
    nkv_err_t nkv_init(void); /* 初始化NanoKV */
#if NKV_ASYNC_ENABLE
    nkv_err_t nkv_init_async(void); /* 使用平台 Flash 配置启动异步挂载 */
#endif

#ifdef __cplusplus
}
#endif

#endif /* __NANOKV_PORT_H */
