/**
 * @file NanoKV_port.c
 * @brief STM32F407 示例分区与 NanoKV 初始化入口
 * @details 两个模块共享物理驱动，各自管理独立的完整擦除扇区。
 */

#include "NanoKV_port.h"

#if NKV_PORT_STM32F407_HAL
    #include "NanoKV_stm32f407.h"
#endif

_Static_assert(NKV_FLASH_BASE + NKV_SECTOR_SIZE * NKV_SECTOR_COUNT <= NLOG_FLASH_BASE, "KV overlaps log");
_Static_assert(NLOG_FLASH_BASE + NKV_SECTOR_SIZE * NLOG_SECTOR_COUNT <= 0x08100000u, "Log exceeds 1 MiB Flash");

static nkv_flash_ops_t g_flash_ops = {
#if NKV_PORT_STM32F407_HAL
    .read  = nkv_stm32f407_read,
    .write = nkv_stm32f407_write,
    .erase = nkv_stm32f407_erase,
#endif
    .base         = NKV_FLASH_BASE,
    .sector_size  = NKV_SECTOR_SIZE,
    .sector_count = NKV_SECTOR_COUNT,
    .align        = 4,
};

void nkv_port_bind(nkv_read_fn read, nkv_write_fn write, nkv_erase_fn erase)
{
    g_flash_ops.read  = read;
    g_flash_ops.write = write;
    g_flash_ops.erase = erase;
}

nkv_err_t nkv_init(void)
{
    nkv_err_t err = nkv_internal_init(&g_flash_ops);
    if (err != NKV_OK)
    {
        return err;
    }
    return nkv_scan();
}

nkv_flash_ops_t nkv_port_log_ops(void)
{
    nkv_flash_ops_t ops = g_flash_ops;
    ops.base            = NLOG_FLASH_BASE;
    ops.sector_count    = NLOG_SECTOR_COUNT;
    return ops;
}

void nkv_task(void)
{
    /* 保留原有的维护入口，默认由写操作推进增量 GC。 */
}
