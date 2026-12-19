/**
 * @file NanoKV_stm32f407.h
 * @brief NanoKV 和 NanoLog 共用的 STM32F407 HAL 回调
 * @note 适用于 1 MiB Flash、2.7–3.6 V 供电的型号。链接脚本需预留扇区 8 至 11。
 */

#ifndef NANOKV_STM32F407_H
#define NANOKV_STM32F407_H

#include "NanoKV.h"
#include "NanoKV_port.h"

#if NKV_PORT_STM32F407_HAL

    #ifdef __cplusplus
extern "C"
{
    #endif

    int nkv_stm32f407_read(uint32_t addr, uint8_t* buf, uint32_t len);
    int nkv_stm32f407_write(uint32_t addr, const uint8_t* buf, uint32_t len);
    int nkv_stm32f407_erase(uint32_t addr);

    #ifdef __cplusplus
}
    #endif

#endif /* NKV_PORT_STM32F407_HAL */
#endif /* NANOKV_STM32F407_H */
