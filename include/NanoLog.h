/**
 * @file NanoLog.h
 * @brief NanoLog - 轻量级嵌入式Flash日志存储库
 * @version 1.0
 * @date 2026-03-15
 *
 * @details 特性介绍：
 * - 环形缓冲：多扇区FIFO环形日志，自动擦除最旧扇区
 * - 变长条目：每条日志包含序号、时间戳、级别、变长数据
 * - 掉电安全：二阶段提交(WRITING->VALID)确保原子写入
 * - CRC校验：MODBUS CRC16保障数据完整性
 * - 顺序迭代：从最旧到最新遍历
 * - 零动态分配：所有内存静态分配，适合MCU
 *
 * @note 使用独立的Flash分区，通过nkv_flash_ops_t复用NanoKV的Flash接口
 */

#ifndef __NANOLOG_H
#define __NANOLOG_H

#include "NanoKV.h" /* 复用 nkv_flash_ops_t, nkv_err_t */

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* ==================== 常量定义 ==================== */
#define NLOG_MAGIC           0x4C47 /* 扇区魔数 "LG" */
#define NLOG_STATE_ERASED    0xFFFF /* 已擦除 */
#define NLOG_STATE_WRITING   0xFFFE /* 写入中 */
#define NLOG_STATE_VALID     0xFFFC /* 有效 */
#define NLOG_HEADER_SIZE     12     /* 条目头: state(2) + seq(4) + timestamp(4) + level(1) + data_len(1) */
#define NLOG_CRC_SIZE        2      /* CRC16 */
#define NLOG_SECTOR_HDR_SIZE 4      /* 扇区头: magic(2) + seq(2) */
#define NLOG_MAX_DATA_LEN    200    /* 单条日志最大数据长度 */
#ifndef NLOG_VERIFY_ON_READ
    #define NLOG_VERIFY_ON_READ 1 /* 读取时校验CRC：0=禁用, 1=启用 */
#endif

    /* ==================== 日志级别 ==================== */
    typedef enum
    {
        NLOG_LEVEL_DEBUG = 0,
        NLOG_LEVEL_INFO  = 1,
        NLOG_LEVEL_WARN  = 2,
        NLOG_LEVEL_ERROR = 3,
    } nlog_level_t;

    /* ==================== 基础结构体 ==================== */

    /* 扇区头 */
    typedef struct
    {
        uint16_t magic; /* 魔数 0x4C47 */
        uint16_t seq;   /* 扇区序号(递增) */
    } NKV_PACKED nlog_sector_hdr_t;

    /* 日志条目头(Flash上的布局) */
    typedef struct
    {
        uint16_t state;     /* 写入状态 */
        uint32_t seq;       /* 全局递增序号 */
        uint32_t timestamp; /* 时间戳(用户定义含义, 如秒/毫秒) */
        uint8_t  level;     /* 日志级别 */
        uint8_t  data_len;  /* 数据长度 */
    } NKV_PACKED nlog_entry_hdr_t;

    /* 迭代器 */
    typedef struct
    {
        uint8_t  sector_idx;    /* 当前扇区索引 */
        uint32_t sector_offset; /* 当前扇区内偏移 */
        uint8_t  finished;      /* 遍历结束标记 */
        uint8_t  direction;     /* 当前仅支持 0=从旧到新 */
    } nlog_iter_t;

    /* 迭代器返回的日志信息 */
    typedef struct
    {
        uint32_t seq;        /* 序号 */
        uint32_t timestamp;  /* 时间戳 */
        uint8_t  level;      /* 级别 */
        uint8_t  data_len;   /* 数据长度 */
        uint32_t flash_addr; /* 数据在Flash中的地址(用于读取) */
    } nlog_entry_info_t;

    /* 统计信息 */
    typedef struct
    {
        uint32_t entry_count;  /* 有效条目数 */
        uint32_t used_bytes;   /* 已使用字节数 */
        uint32_t total_bytes;  /* 总可用字节数 */
        uint8_t  sector_count; /* 使用的扇区数 */
        uint32_t next_seq;     /* 下一条日志序号 */
    } nlog_stats_t;

    /* 主实例结构 */
    typedef struct
    {
        nkv_flash_ops_t flash;         /* Flash操作 */
        uint8_t         initialized;   /* 初始化标记 */
        uint8_t         active_sector; /* 当前写入扇区 */
        uint16_t        sector_seq;    /* 扇区序号 */
        uint32_t        write_offset;  /* 当前写入偏移 */
        uint32_t        next_seq;      /* 下一条日志的全局序号 */
        uint8_t         oldest_sector; /* 最旧数据所在扇区 */
    } nlog_instance_t;

    /* ==================== API ==================== */

    /* 仅全 0xFF 分区自动建日志。发现 KV 扇区或无日志头的非空分区时返回 NKV_ERR_INVALID，
     * 读取失败返回 NKV_ERR_FLASH。上述情况均不会写入或擦除 Flash。 */
    nkv_err_t nlog_init(const nkv_flash_ops_t* ops);
    /* 显式擦除已配置分区并重建日志，包括分区内原有的非日志数据。 */
    nkv_err_t nlog_format(void);

    /* 写入日志 */
    nkv_err_t nlog_write(nlog_level_t level, uint32_t timestamp, const void* data, uint8_t len);

    /* 迭代器(从旧到新) */
    void      nlog_iter_init(nlog_iter_t* iter);                                      /* 初始化迭代器(旧→新) */
    uint8_t   nlog_iter_next(nlog_iter_t* iter, nlog_entry_info_t* info);             /* 获取下一条 */
    nkv_err_t nlog_iter_read(const nlog_entry_info_t* info, void* buf, uint8_t size); /* 读取数据 */

    /* 统计 */
    void nlog_get_stats(nlog_stats_t* stats);

    /* 内部访问(测试用) */
    nlog_instance_t* nlog_get_instance(void);

#ifdef __cplusplus
}
#endif

#endif /* __NANOLOG_H */
