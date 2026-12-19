/**
 * @file NanoKV_port.h
 * @brief STM32F407 1 MiB 示例分区及初始化接口
 * @details 使用前在链接脚本中预留扇区 8 至 11，旧版四扇区 KV 需要先迁移。
 */

#ifndef NANOKV_PORT_H
#define NANOKV_PORT_H

#include "NanoKV.h"

#ifndef NKV_PORT_STM32F407_HAL
    #define NKV_PORT_STM32F407_HAL 0
#endif

#define NKV_FLASH_BASE    0x08080000u
#define NKV_SECTOR_SIZE   (128u * 1024u)
#define NKV_SECTOR_COUNT  2u
#define NLOG_FLASH_BASE   0x080C0000u
#define NLOG_SECTOR_COUNT 2u

#ifdef __cplusplus
extern "C"
{
#endif

    /* 无 HAL 时，先绑定同一片 Flash 的三个回调。其他分区布局直接使用 nkv_internal_init 和 nlog_init。 */
    void            nkv_port_bind(nkv_read_fn read, nkv_write_fn write, nkv_erase_fn erase);
    nkv_err_t       nkv_init(void);
    nkv_flash_ops_t nkv_port_log_ops(void);
    void            nkv_task(void);

#ifdef __cplusplus
}
#endif

#endif /* NANOKV_PORT_H */
