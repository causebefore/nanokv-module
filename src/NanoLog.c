/**
 * @file NanoLog.c
 * @brief NanoLog - 轻量级嵌入式Flash日志存储实现
 * @version 1.0
 * @date 2026-03-15
 *
 * @details 核心功能：
 * - 环形缓冲：多扇区FIFO环形日志，自动擦除最旧扇区
 * - 变长条目：每条日志包含序号、时间戳、级别、变长数据
 * - 掉电安全：二阶段提交(WRITING->VALID)确保原子写入
 * - CRC校验：MODBUS CRC16保障数据完整性
 * - 双向迭代：支持从最新到最旧或从最旧到最新遍历
 */

#include "NanoLog.h"

#include <string.h>

/* ==================== 内部实例与辅助宏 ==================== */
static nlog_instance_t g_nlog = {0};

#define NLOG_SECTOR_ADDR(idx) (g_nlog.flash.base + (idx) * g_nlog.flash.sector_size)
#define NLOG_ALIGN(x)         (((x) + (g_nlog.flash.align - 1U)) & ~(g_nlog.flash.align - 1U))
#define NLOG_ALIGNED_HDR_SIZE NLOG_ALIGN(NLOG_SECTOR_HDR_SIZE)
#define NLOG_ENTRY_SIZE(dlen) NLOG_ALIGN(NLOG_HEADER_SIZE + (dlen) + NLOG_CRC_SIZE)
#define NLOG_ENTRY_VALID(e)   ((e).data_len <= NLOG_MAX_DATA_LEN)

/* ==================== CRC16计算 ==================== */
/* 计算MODBUS CRC16校验值 */
static uint16_t calc_crc16(const uint8_t* data, uint32_t len)
{
    uint16_t crc = 0xFFFF;
    for (uint32_t i = 0; i < len; i++)
    {
        crc ^= data[i];
        for (uint8_t j = 0; j < 8; j++)
            crc = (crc & 1) ? ((crc >> 1) ^ 0xA001) : (crc >> 1);
    }
    return crc;
}

/* ==================== 内部辅助函数 ==================== */

/**
 * @brief 快速探测Flash范围是否全为0xFF
 * @param addr 起始地址
 * @param size 大小
 * @return 1=全为0xFF, 0=存在非0xFF字节
 */
static uint8_t nlog_is_erased(uint32_t addr, uint32_t size)
{
    uint32_t buf[16]; /* 每次读取64字节 */
    uint32_t len;
    while (size > 0)
    {
        len = (size > sizeof(buf)) ? sizeof(buf) : size;
        if (g_nlog.flash.read(addr, (uint8_t*) buf, len) != 0)
            return 0;

        uint32_t words = len / 4;
        for (uint32_t i = 0; i < words; i++)
        {
            if (buf[i] != 0xFFFFFFFF)
                return 0;
        }
        for (uint32_t i = words * 4; i < len; i++)
        {
            if (((uint8_t*) buf)[i] != 0xFF)
                return 0;
        }
        addr += len;
        size -= len;
    }
    return 1;
}

/* 读取扇区头 */
static int nlog_read_sector_hdr(uint8_t idx, nlog_sector_hdr_t* hdr)
{
    return g_nlog.flash.read(NLOG_SECTOR_ADDR(idx), (uint8_t*) hdr, sizeof(nlog_sector_hdr_t));
}

/* 更新条目状态 */
static nkv_err_t nlog_update_state(uint32_t addr, uint16_t state)
{
    static uint8_t buf[32];

    /* 先读取原有数据 */
    if (g_nlog.flash.read(addr, buf, g_nlog.flash.align) != 0)
        return NKV_ERR_FLASH;

    /* 只更新state字段 */
    memcpy(buf, &state, sizeof(state));

    return (g_nlog.flash.write(addr, buf, g_nlog.flash.align) == 0) ? NKV_OK : NKV_ERR_FLASH;
}

/* ==================== 公共API ==================== */

nkv_err_t nlog_init(const nkv_flash_ops_t* ops)
{
    /* 1. 参数验证 */
    if (!ops || !ops->read || !ops->write || !ops->erase)
        return NKV_ERR_INVALID;
    if (ops->sector_count < 2)
        return NKV_ERR_INVALID;
    if (ops->align == 0 || (ops->align & (ops->align - 1)) != 0 || ops->align > 32)
        return NKV_ERR_INVALID;

    /* 2. 初始化全局实例 */
    memset(&g_nlog, 0, sizeof(g_nlog));
    g_nlog.flash = *ops;

    /* 3. 扫描所有扇区 */
    uint8_t  found         = 0;
    uint8_t  active_idx    = 0;
    uint16_t max_seq       = 0;
    uint32_t max_entry_seq = 0;

    for (uint8_t i = 0; i < ops->sector_count; i++)
    {
        nlog_sector_hdr_t hdr;
        if (nlog_read_sector_hdr(i, &hdr) != 0)
            return NKV_ERR_FLASH;
        if (hdr.magic == NLOG_MAGIC)
        {
            /* 序号回绕处理：使用带符号差值比较 */
            if (!found || (int16_t) (hdr.seq - max_seq) > 0)
            {
                max_seq    = hdr.seq;
                active_idx = i;
                found      = 1;
            }
        }
    }

    /* 4. 如果没有找到有效扇区，格式化 */
    if (!found)
        return nlog_format();

    /* 5. 设置活动扇区 */
    g_nlog.active_sector = active_idx;
    g_nlog.sector_seq    = max_seq;

    /* 6. 在活动扇区中遍历条目，找到写入偏移和最大条目序号 */
    uint32_t sector      = NLOG_SECTOR_ADDR(active_idx);
    uint32_t sector_size = ops->sector_size;
    uint32_t offset      = NLOG_ALIGNED_HDR_SIZE;

    while (offset <= sector_size - NLOG_ALIGN(NLOG_HEADER_SIZE))
    {
        nlog_entry_hdr_t entry;
        if (g_nlog.flash.read(sector + offset, (uint8_t*) &entry, sizeof(nlog_entry_hdr_t)) != 0)
            return NKV_ERR_FLASH;

        if (entry.state == NLOG_STATE_ERASED)
        {
            /* 发现0xFFFF，进一步确认后面是否全是0xFF */
            if (nlog_is_erased(sector + offset, (sector_size - offset > 32) ? 32 : (sector_size - offset)))
            {
                break;
            }
        }

        /* 如果是有效条目，记录最大序号 */
        if (entry.state == NLOG_STATE_VALID && entry.seq > max_entry_seq)
            max_entry_seq = entry.seq;

        if (!NLOG_ENTRY_VALID(entry))
            break;

        uint32_t entry_size = NLOG_ENTRY_SIZE(entry.data_len);
        if (entry_size < NLOG_ALIGN(NLOG_HEADER_SIZE + NLOG_CRC_SIZE) || offset + entry_size > sector_size)
            break;

        offset += entry_size;
    }

    g_nlog.write_offset = offset;
    g_nlog.next_seq     = max_entry_seq + 1;

    /* 7. 遍历所有其他有效扇区，找到全局最大条目序号 */
    for (uint8_t i = 0; i < ops->sector_count; i++)
    {
        if (i == active_idx)
            continue;
        nlog_sector_hdr_t hdr;
        if (nlog_read_sector_hdr(i, &hdr) != 0)
            return NKV_ERR_FLASH;
        if (hdr.magic != NLOG_MAGIC)
            continue;

        /* 遍历该扇区的所有条目 */
        uint32_t s_offset = NLOG_ALIGNED_HDR_SIZE;
        while (s_offset <= sector_size - NLOG_ALIGN(NLOG_HEADER_SIZE))
        {
            nlog_entry_hdr_t entry;
            if (g_nlog.flash.read(NLOG_SECTOR_ADDR(i) + s_offset, (uint8_t*) &entry, sizeof(nlog_entry_hdr_t)) != 0)
                return NKV_ERR_FLASH;
            if (entry.state == NLOG_STATE_ERASED)
                break;

            if (entry.state == NLOG_STATE_VALID && entry.seq > max_entry_seq)
                max_entry_seq = entry.seq;

            if (!NLOG_ENTRY_VALID(entry))
                break;

            uint32_t entry_size = NLOG_ENTRY_SIZE(entry.data_len);
            if (entry_size < NLOG_ALIGN(NLOG_HEADER_SIZE + NLOG_CRC_SIZE) || s_offset + entry_size > sector_size)
                break;

            s_offset += entry_size;
        }
    }
    g_nlog.next_seq = max_entry_seq + 1;

    /* 8. 确定最旧扇区：从活动扇区往回走，第一个有效扇区就是 */
    uint8_t oldest_idx = active_idx;
    uint8_t found_old  = 0;
    for (uint8_t i = 1; i <= ops->sector_count; i++)
    {
        uint8_t           idx = (active_idx + ops->sector_count - i) % ops->sector_count;
        nlog_sector_hdr_t hdr;
        if (nlog_read_sector_hdr(idx, &hdr) == 0 && hdr.magic == NLOG_MAGIC)
        {
            /* 使用带符号差值比较，找到序号最小的 */
            if (!found_old || (int16_t) (hdr.seq - max_seq) < 0)
            {
                oldest_idx = idx;
                found_old  = 1;
            }
        }
    }
    g_nlog.oldest_sector = oldest_idx;

    /* 9. 标记初始化完成 */
    g_nlog.initialized = 1;
    return NKV_OK;
}

nkv_err_t nlog_format(void)
{
    /* 1. 擦除所有扇区（如果已经擦除则跳过） */
    for (uint8_t i = 0; i < g_nlog.flash.sector_count; i++)
    {
        uint32_t addr = NLOG_SECTOR_ADDR(i);
        if (!nlog_is_erased(addr, g_nlog.flash.sector_size))
        {
            if (g_nlog.flash.erase(addr) != 0)
                return NKV_ERR_FLASH;
        }
    }

    /* 2. 写入扇区0的头 */
    nlog_sector_hdr_t hdr     = {.magic = NLOG_MAGIC, .seq = 1};
    uint32_t          hdr_len = NLOG_ALIGN(sizeof(nlog_sector_hdr_t));
    uint8_t           buf[32];

    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, &hdr, sizeof(hdr));

    if (g_nlog.flash.write(NLOG_SECTOR_ADDR(0), buf, hdr_len) != 0)
        return NKV_ERR_FLASH;

    /* 3. 重置全局状态 */
    g_nlog.active_sector = 0;
    g_nlog.sector_seq    = 1;
    g_nlog.write_offset  = NLOG_ALIGNED_HDR_SIZE;
    g_nlog.next_seq      = 1;
    g_nlog.oldest_sector = 0;
    g_nlog.initialized   = 1;

    return NKV_OK;
}

nkv_err_t nlog_write(nlog_level_t level, uint32_t timestamp, const void* data, uint8_t len)
{
    /* 1. 参数验证 */
    if (!g_nlog.initialized)
        return NKV_ERR_INVALID;
    if ((uintmax_t) level > NLOG_LEVEL_ERROR)
        return NKV_ERR_INVALID;
    if (len > 0 && !data)
        return NKV_ERR_INVALID;
    if (len > NLOG_MAX_DATA_LEN)
        return NKV_ERR_INVALID;

    /* 2. 计算条目大小 */
    uint32_t entry_size = NLOG_ENTRY_SIZE(len);

    /* 3. 检查是否需要切换扇区 */
    if (g_nlog.write_offset + entry_size > g_nlog.flash.sector_size)
    {
        uint8_t next_idx = (g_nlog.active_sector + 1) % g_nlog.flash.sector_count;

        /* 擦除下一个扇区（FIFO策略，可能丢失最旧日志） */
        if (!nlog_is_erased(NLOG_SECTOR_ADDR(next_idx), g_nlog.flash.sector_size))
        {
            if (g_nlog.flash.erase(NLOG_SECTOR_ADDR(next_idx)) != 0)
                return NKV_ERR_FLASH;
        }

        /* 写入新扇区头 */
        nlog_sector_hdr_t hdr     = {.magic = NLOG_MAGIC, .seq = g_nlog.sector_seq + 1};
        uint32_t          hdr_len = NLOG_ALIGN(sizeof(nlog_sector_hdr_t));
        uint8_t           sbuf[32];

        memset(sbuf, 0xFF, sizeof(sbuf));
        memcpy(sbuf, &hdr, sizeof(hdr));

        if (g_nlog.flash.write(NLOG_SECTOR_ADDR(next_idx), sbuf, hdr_len) != 0)
            return NKV_ERR_FLASH;

        /* 更新活动扇区 */
        g_nlog.active_sector = next_idx;
        g_nlog.sector_seq    = hdr.seq;
        g_nlog.write_offset  = NLOG_ALIGNED_HDR_SIZE;

        /* 如果下一个扇区就是最旧扇区，则更新最旧扇区指针 */
        if (next_idx == g_nlog.oldest_sector)
            g_nlog.oldest_sector = (g_nlog.oldest_sector + 1) % g_nlog.flash.sector_count;
    }

    /* 4. 构建条目 */
    static uint8_t   buf[NLOG_HEADER_SIZE + NLOG_MAX_DATA_LEN + NLOG_CRC_SIZE + 32];
    nlog_entry_hdr_t entry;

    memset(buf, 0xFF, entry_size);
    entry.state     = NLOG_STATE_WRITING;
    entry.seq       = g_nlog.next_seq;
    entry.timestamp = timestamp;
    entry.level     = (uint8_t) level;
    entry.data_len  = len;
    memcpy(buf, &entry, sizeof(entry));

    /* 复制数据 */
    if (len > 0 && data)
        memcpy(buf + NLOG_HEADER_SIZE, data, len);

    /* 计算CRC：覆盖seq(4) + timestamp(4) + level(1) + data_len(1) + data(len) = 10 + len字节 */
    uint16_t crc = calc_crc16(buf + 2, 10 + len); /* 从seq字段开始，跳过state */
    memcpy(buf + NLOG_HEADER_SIZE + len, &crc, NLOG_CRC_SIZE);

    /* 5. 写入Flash */
    uint32_t entry_addr = NLOG_SECTOR_ADDR(g_nlog.active_sector) + g_nlog.write_offset;
    if (g_nlog.flash.write(entry_addr, buf, entry_size) != 0)
        return NKV_ERR_FLASH;

    /* 6. 两阶段提交：更新状态为VALID */
    nkv_err_t err = nlog_update_state(entry_addr, NLOG_STATE_VALID);
    if (err != NKV_OK)
        return err;

    /* 7. 更新偏移和序号 */
    g_nlog.write_offset += entry_size;
    g_nlog.next_seq++;

    return NKV_OK;
}

void nlog_iter_init(nlog_iter_t* iter)
{
    if (!iter)
        return;
    iter->sector_idx    = g_nlog.oldest_sector;
    iter->sector_offset = NLOG_ALIGNED_HDR_SIZE;
    iter->finished      = 0;
    iter->direction     = 0; /* 0=从旧到新 */
}

uint8_t nlog_iter_next(nlog_iter_t* iter, nlog_entry_info_t* info)
{
    if (!iter || !info || iter->finished)
        return 0;

    while (1)
    {
        /* 检查是否到达活动扇区的写入位置 */
        if (iter->sector_idx == g_nlog.active_sector && iter->sector_offset >= g_nlog.write_offset)
        {
            iter->finished = 1;
            return 0;
        }

        /* 读取条目头 */
        uint32_t         addr = NLOG_SECTOR_ADDR(iter->sector_idx) + iter->sector_offset;
        nlog_entry_hdr_t entry;
        if (g_nlog.flash.read(addr, (uint8_t*) &entry, sizeof(nlog_entry_hdr_t)) != 0)
        {
            iter->finished = 1;
            return 0;
        }

        /* 检查是否到达扇区末尾（ERASED状态） */
        if (entry.state == NLOG_STATE_ERASED)
        {
            /* 前进到下一个扇区 */
            if (iter->sector_idx == g_nlog.active_sector)
            {
                /* 已经遍历完所有扇区 */
                iter->finished = 1;
                return 0;
            }

            iter->sector_idx    = (iter->sector_idx + 1) % g_nlog.flash.sector_count;
            iter->sector_offset = NLOG_ALIGNED_HDR_SIZE;

            /* 检查是否环绕了一圈（不应该发生，除非逻辑错误） */
            if (iter->sector_idx == (g_nlog.active_sector + 1) % g_nlog.flash.sector_count)
            {
                iter->finished = 1;
                return 0;
            }

            /* 检查新扇区是否有效 */
            nlog_sector_hdr_t hdr;
            if (nlog_read_sector_hdr(iter->sector_idx, &hdr) != 0 || hdr.magic != NLOG_MAGIC)
            {
                /* 跳过无效扇区 */
                continue;
            }
            continue;
        }

        if (!NLOG_ENTRY_VALID(entry))
        {
            iter->finished = 1;
            return 0;
        }

        uint32_t entry_size = NLOG_ENTRY_SIZE(entry.data_len);
        if (iter->sector_offset + entry_size > g_nlog.flash.sector_size)
        {
            iter->finished = 1;
            return 0;
        }

        /* 有效条目 */
        if (entry.state == NLOG_STATE_VALID)
        {
            info->seq        = entry.seq;
            info->timestamp  = entry.timestamp;
            info->level      = entry.level;
            info->data_len   = entry.data_len;
            info->flash_addr = addr + NLOG_HEADER_SIZE;

            iter->sector_offset += entry_size;
            return 1;
        }

        /* WRITING状态（写入中断），跳过 */
        if (entry.state == NLOG_STATE_WRITING)
        {
            iter->sector_offset += entry_size;
            continue;
        }

        /* 其他状态（损坏），尝试跳过 */
        iter->sector_offset += entry_size;
    }
}

nkv_err_t nlog_iter_read(const nlog_entry_info_t* info, void* buf, uint8_t size)
{
    if (!info || !buf)
        return NKV_ERR_INVALID;
    if (info->flash_addr < NLOG_HEADER_SIZE)
        return NKV_ERR_INVALID;

#if NLOG_VERIFY_ON_READ
    {
        nlog_entry_hdr_t hdr;
        uint8_t          verify_buf[10 + NLOG_MAX_DATA_LEN];
        uint16_t         stored_crc;
        uint16_t         calc_crc;
        uint32_t         hdr_addr = info->flash_addr - NLOG_HEADER_SIZE;

        if (g_nlog.flash.read(hdr_addr, (uint8_t*) &hdr, sizeof(hdr)) != 0)
            return NKV_ERR_FLASH;

        if (hdr.state != NLOG_STATE_VALID || !NLOG_ENTRY_VALID(hdr) || hdr.level > (uint8_t) NLOG_LEVEL_ERROR)
            return NKV_ERR_INVALID;

        if (hdr.data_len != info->data_len)
            return NKV_ERR_INVALID;

        if (g_nlog.flash.read(hdr_addr + 2, verify_buf, (uint32_t) (10 + hdr.data_len)) != 0)
            return NKV_ERR_FLASH;
        if (g_nlog.flash.read(hdr_addr + NLOG_HEADER_SIZE + hdr.data_len, (uint8_t*) &stored_crc, NLOG_CRC_SIZE) != 0)
            return NKV_ERR_FLASH;

        calc_crc = calc_crc16(verify_buf, (uint32_t) (10 + hdr.data_len));
        if (calc_crc != stored_crc)
            return NKV_ERR_CRC;

        uint8_t len = (hdr.data_len < size) ? hdr.data_len : size;
        if (len > 0)
            memcpy(buf, verify_buf + 10, len);
        return NKV_OK;
    }
#else
    uint8_t len = (info->data_len < size) ? info->data_len : size;
    if (len == 0)
        return NKV_OK;

    if (g_nlog.flash.read(info->flash_addr, (uint8_t*) buf, len) != 0)
        return NKV_ERR_FLASH;

    return NKV_OK;
#endif
}

void nlog_get_stats(nlog_stats_t* stats)
{
    if (!stats)
        return;

    memset(stats, 0, sizeof(nlog_stats_t));

    if (!g_nlog.initialized)
        return;

    /* 遍历所有有效条目 */
    uint32_t entry_count = 0;
    uint32_t used_bytes  = 0;

    for (uint8_t i = 0; i < g_nlog.flash.sector_count; i++)
    {
        /* 检查扇区是否有效 */
        nlog_sector_hdr_t hdr;
        if (nlog_read_sector_hdr(i, &hdr) != 0)
            continue;
        if (hdr.magic != NLOG_MAGIC)
            continue;

        /* 遍历该扇区的条目 */
        uint32_t sector_size = g_nlog.flash.sector_size;
        uint32_t offset      = NLOG_ALIGNED_HDR_SIZE;

        while (offset <= sector_size - NLOG_ALIGN(NLOG_HEADER_SIZE))
        {
            nlog_entry_hdr_t entry;
            if (g_nlog.flash.read(NLOG_SECTOR_ADDR(i) + offset, (uint8_t*) &entry, sizeof(nlog_entry_hdr_t)) != 0)
                break;

            if (entry.state == NLOG_STATE_ERASED)
                break;

            if (!NLOG_ENTRY_VALID(entry))
                break;

            uint32_t entry_size = NLOG_ENTRY_SIZE(entry.data_len);
            if (entry_size < NLOG_ALIGN(NLOG_HEADER_SIZE + NLOG_CRC_SIZE) || offset + entry_size > sector_size)
                break;

            if (entry.state == NLOG_STATE_VALID)
            {
                entry_count++;
                used_bytes += entry_size;
            }

            offset += entry_size;
        }
    }

    stats->entry_count  = entry_count;
    stats->used_bytes   = used_bytes;
    stats->total_bytes  = g_nlog.flash.sector_size * g_nlog.flash.sector_count;
    stats->sector_count = g_nlog.flash.sector_count;
    stats->next_seq     = g_nlog.next_seq;
}

nlog_instance_t* nlog_get_instance(void)
{
    return &g_nlog;
}
