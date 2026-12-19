/**
 * @file NanoKV_port.c
 * @brief NanoKV移植层实现
 * @note 实现Flash读写擦除操作
 */

#include "NanoKV_port.h"

#include "NanoKV.h"

#include <inttypes.h>


#define NKV_FLASH_SIZE (NKV_SECTOR_SIZE * NKV_SECTOR_COUNT)

#if !NKV_PORT_EXTERNAL_FLASH
/* Flash读取 */
static int nkv_port_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    (void) addr;
    (void) buf;
    (void) len;
    return -1; /* TODO: 接入目标 MCU 的 Flash 读取接口 */
}

/* Flash写入 */
static int nkv_port_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    (void) addr;
    (void) buf;
    (void) len;
    return -1; /* TODO: 接入目标 MCU 的 Flash 写入接口 */
}

/* Flash擦除 */
static int nkv_port_erase(uint32_t addr)
{
    (void) addr;
    return -1; /* TODO: 接入目标 MCU 的 Flash 擦除接口 */
}
#endif

/* Flash操作配置 */
static const nkv_flash_ops_t g_flash_ops = {.read         = nkv_port_read,
                                            .write        = nkv_port_write,
                                            .erase        = nkv_port_erase,
                                            .base         = NKV_FLASH_BASE,
                                            .sector_size  = NKV_SECTOR_SIZE,
                                            .sector_count = NKV_SECTOR_COUNT,
                                            .align        = NKV_FLASH_ALIGN};

#if NKV_ASYNC_ENABLE
nkv_err_t nkv_init_async(void)
{
    if (nkv_is_busy())
    {
        return NKV_ERR_BUSY;
    }
    nkv_err_t err = nkv_internal_init(&g_flash_ops);
    return err == NKV_OK ? nkv_scan_async() : err;
}
#endif

/* 初始化NanoKV */
nkv_err_t nkv_init(void)
{
    if (nkv_is_busy())
    {
        return NKV_ERR_BUSY;
    }
    NKV_LOG_I("NanoKV initializing...");

    /* 内部初始化 */
    nkv_err_t ret = nkv_internal_init(&g_flash_ops);
    if (ret != NKV_OK)
    {
        NKV_LOG_E("Internal init failed: %d", ret);
        return ret;
    }

    /* 扫描并恢复状态 */
    ret = nkv_scan();
    if (ret != NKV_OK)
    {
        NKV_LOG_E("Scan failed: %d", ret);
        return ret;
    }

    /* 打印状态 */
    uint32_t used, total;
    nkv_get_usage(&used, &total);
    NKV_LOG_I("NanoKV OK! Size: %" PRIu32 "KB, Usage: %" PRIu32 "/%" PRIu32 " (%.1f%%)",
              (uint32_t) (NKV_FLASH_SIZE / 1024),
              used,
              total,
              (float) used / total * 100.0f);

#if NKV_CACHE_ENABLE
    NKV_LOG_I("Cache: LFU, %d entries", NKV_CACHE_SIZE);
#endif

    return NKV_OK;
}
