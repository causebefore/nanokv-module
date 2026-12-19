/**
 * @file NanoKV_stm32f407.c
 * @brief STM32F407 片内 Flash 读写与单扇区擦除
 * @details 扇区 8 至 11 等大，按 32 位字编程和电压范围 3 擦除。
 */

#include "NanoKV_stm32f407.h"

#if NKV_PORT_STM32F407_HAL

    #include "stm32f4xx_hal.h"

    #include <string.h>

static uint8_t in_flash_range(uint32_t addr, uint32_t len)
{
    return addr >= NKV_FLASH_BASE && addr <= FLASH_END && len > 0u && len <= FLASH_END - addr + 1u;
}

int nkv_stm32f407_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    if (!buf || !in_flash_range(addr, len))
    {
        return -1;
    }
    memcpy(buf, (const void*) (uintptr_t) addr, len);
    return 0;
}

int nkv_stm32f407_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    if (!buf || !in_flash_range(addr, len) || addr % 4u != 0u || len % 4u != 0u)
    {
        return -1;
    }
    if (HAL_FLASH_Unlock() != HAL_OK)
    {
        return -1;
    }

    HAL_StatusTypeDef status = HAL_OK;
    for (uint32_t offset = 0; offset < len; offset += sizeof(uint32_t))
    {
        /* 调用方的字节缓冲区不要求按字对齐。 */
        uint32_t word;
        memcpy(&word, buf + offset, sizeof(word));
        status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + offset, word);
        if (status != HAL_OK)
        {
            break;
        }
    }
    return HAL_FLASH_Lock() == HAL_OK && status == HAL_OK ? 0 : -1;
}

int nkv_stm32f407_erase(uint32_t addr)
{
    if (!in_flash_range(addr, NKV_SECTOR_SIZE) || (addr - NKV_FLASH_BASE) % NKV_SECTOR_SIZE != 0u)
    {
        return -1;
    }

    FLASH_EraseInitTypeDef erase = {
        .TypeErase    = FLASH_TYPEERASE_SECTORS,
        .Sector       = FLASH_SECTOR_8 + (addr - NKV_FLASH_BASE) / NKV_SECTOR_SIZE,
        .NbSectors    = 1u,
        .VoltageRange = FLASH_VOLTAGE_RANGE_3,
    };
    if (HAL_FLASH_Unlock() != HAL_OK)
    {
        return -1;
    }
    uint32_t          sector_error;
    HAL_StatusTypeDef status = HAL_FLASHEx_Erase(&erase, &sector_error);
    return HAL_FLASH_Lock() == HAL_OK && status == HAL_OK ? 0 : -1;
}

#endif /* NKV_PORT_STM32F407_HAL */
