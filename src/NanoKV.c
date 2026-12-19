/**
 * @file NanoKV.c
 * @brief NanoKV - 轻量级嵌入式KV存储实现
 * @version 4.0
 * @date 2026-03-15
 *
 * @details 核心功能：
 * - KV存储：键值对存储，支持默认值回退
 * - LFU缓存：加速热点数据读取，可配置缓存大小
 * - 增量GC：分摊垃圾回收开销，避免长时间阻塞
 * - 掉电安全：WRITING→VALID状态机保护数据完整性
 * - 多扇区环形：充分利用Flash空间，自动磨损均衡
 */

#include "NanoKV.h"

#include <string.h>

/* ==================== 内部实例与辅助宏 ==================== */
static nkv_instance_t g_nkv = {0};

/* 前向声明 */
static nkv_err_t nkv_sync_version(void);
static nkv_err_t initialize_blank_storage(void);
static nkv_err_t update_entry_state(uint32_t addr, uint16_t state);
static nkv_err_t storage_append_entry(const uint8_t* buf, uint32_t size);
static nkv_err_t storage_ensure_space(uint32_t needed);

#define NKV_VER_KEY "__nkv_ver__"

#define SECTOR_ADDR(i)    (g_nkv.flash.base + (i) * g_nkv.flash.sector_size)                       // 扇区地址
#define ALIGN(x)          (((uint32_t) (x) + (g_nkv.flash.align - 1)) & ~(g_nkv.flash.align - 1))  // 对齐
#define ALIGNED_HDR_SIZE  ALIGN(NKV_SECTOR_HDR_SIZE)
#define PREV_SECTOR(c, o) (((c) + g_nkv.flash.sector_count - (o)) % g_nkv.flash.sector_count)
#define ENTRY_SIZE(e)     ALIGN(NKV_HEADER_SIZE + (e).key_len + (e).val_len + NKV_CRC_SIZE)
#define MAX_ENTRY_SIZE    (NKV_HEADER_SIZE + NKV_MAX_KEY_LEN + NKV_MAX_VALUE_LEN + NKV_CRC_SIZE + 32)
#define ENTRY_VALID(e)    ((e).key_len > 0 && (e).key_len < NKV_MAX_KEY_LEN && (e).val_len <= NKV_MAX_VALUE_LEN)

/* ==================== 第1层：Flash 辅助 ==================== */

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

/* 计算键哈希值(用于GC加速) */
static uint8_t hash_key(const char* key, uint8_t len)
{
    uint16_t hash = 0;
    for (uint8_t i = 0; i < len; i++)
        hash = (uint16_t) (hash * 31u + (uint8_t) key[i]);
    return (uint8_t) (hash & 0xFF);
}

static uint8_t validate_key_len(const char* key, uint8_t* out_len)
{
    size_t len;

    if (!key || !out_len)
        return 0;

    len = strlen(key);
    if (len == 0 || len >= NKV_MAX_KEY_LEN)
        return 0;

    *out_len = (uint8_t) len;
    return 1;
}

#if NKV_NS_ENABLE
static uint8_t validate_ns_len(const char* ns, uint8_t* out_len)
{
    size_t len;

    if (!ns || !out_len)
        return 0;

    len = strlen(ns);
    if (len == 0 || len >= NKV_NS_MAX_LEN)
        return 0;

    *out_len = (uint8_t) len;
    return 1;
}

#endif

/**
 * @brief 快速探测 Flash 范围是否全为 0xFF
 * @param addr 起始地址
 * @param size 大小
 * @param erased 全为 0xFF 时置 1，有非 0xFF 字节时置 0
 * @return 读失败返回 NKV_ERR_FLASH，不能据此决定擦除
 */
static nkv_err_t check_erased(uint32_t addr, uint32_t size, uint8_t* erased)
{
    uint32_t buf[16]; /* 每次读取 64 字节 */
    uint32_t len;
    *erased = 0;
    while (size > 0)
    {
        len = (size > sizeof(buf)) ? sizeof(buf) : size;
        if (g_nkv.flash.read(addr, (uint8_t*) buf, len) != 0)
        {
            return NKV_ERR_FLASH;
        }

        uint32_t words = len / 4;
        for (uint32_t i = 0; i < words; i++)
        {
            if (buf[i] != 0xFFFFFFFF)
                return NKV_OK;
        }
        for (uint32_t i = words * 4; i < len; i++)
        {
            if (((uint8_t*) buf)[i] != 0xFF)
                return NKV_OK;
        }
        addr += len;
        size -= len;
    }
    *erased = 1;
    return NKV_OK;
}

static nkv_err_t erase_sector_if_needed(uint8_t idx)
{
    uint32_t  addr = SECTOR_ADDR(idx);
    uint8_t   erased;
    nkv_err_t err = check_erased(addr, g_nkv.flash.sector_size, &erased);
    if (err != NKV_OK || erased)
    {
        return err;
    }
    if (g_nkv.flash.erase(addr) != 0)
    {
        return NKV_ERR_FLASH;
    }
    g_nkv.erase_count[idx]++;
    return NKV_OK;
}

/* ==================== 第2层：Record 编解码 ==================== */

/**
 * @brief 将 key+value 编码为 Flash 条目格式（WRITING 状态）
 * @param buf 输出缓冲区（至少 MAX_ENTRY_SIZE 字节）
 * @param key 键名
 * @param key_len 键长度
 * @param val 值数据（可为 NULL，此时 val_len 须为 0）
 * @param val_len 值长度
 * @return 对齐后的条目总大小（字节）
 */
uint32_t nkv_record_encode(uint8_t* buf, const char* key, uint8_t key_len, const void* val, uint8_t val_len)
{
    uint32_t    entry_size = ALIGN(NKV_HEADER_SIZE + key_len + val_len + NKV_CRC_SIZE);
    nkv_entry_t entry;

    memset(buf, 0xFF, entry_size);
    entry.state    = NKV_STATE_WRITING;
    entry.key_len  = key_len;
    entry.val_len  = val_len;
    entry.key_hash = hash_key(key, key_len);
    entry.reserved = 0xFF;
    memcpy(buf, &entry, NKV_HEADER_SIZE);

    memcpy(buf + NKV_HEADER_SIZE, key, key_len);
    if (val_len > 0 && val)
        memcpy(buf + NKV_HEADER_SIZE + key_len, val, val_len);

    uint16_t crc = calc_crc16(buf + NKV_HEADER_SIZE, key_len + val_len);
    memcpy(buf + NKV_HEADER_SIZE + key_len + val_len, &crc, NKV_CRC_SIZE);

    return entry_size;
}

/**
 * @brief 从 Flash 读取条目的 value 部分（含可选 CRC 校验）
 * @param addr 条目在 Flash 中的起始地址
 * @param entry 已读取的条目头
 * @param buf 输出缓冲区
 * @param size 缓冲区大小
 * @param out_len 实际读取的长度（可为 NULL）
 * @return NKV_OK / NKV_ERR_CRC / NKV_ERR_FLASH
 */
nkv_err_t nkv_record_read_value(uint32_t addr, const nkv_entry_t* entry, void* buf, uint8_t size, uint8_t* out_len)
{
#if NKV_VERIFY_ON_READ
    static uint8_t verify_buf[NKV_MAX_KEY_LEN + NKV_MAX_VALUE_LEN];
    uint16_t       data_len = entry->key_len + entry->val_len;
    uint16_t       stored_crc, computed_crc;

    if (g_nkv.flash.read(addr + NKV_HEADER_SIZE, verify_buf, data_len) != 0)
        return NKV_ERR_FLASH;
    if (g_nkv.flash.read(addr + NKV_HEADER_SIZE + data_len, (uint8_t*) &stored_crc, NKV_CRC_SIZE) != 0)
        return NKV_ERR_FLASH;

    computed_crc = calc_crc16(verify_buf, data_len);
    if (computed_crc != stored_crc)
        return NKV_ERR_CRC;

    uint8_t len = (entry->val_len < size) ? entry->val_len : size;
    memcpy(buf, verify_buf + entry->key_len, len);
    if (out_len)
        *out_len = len;
#else
    uint8_t len = (entry->val_len < size) ? entry->val_len : size;
    if (g_nkv.flash.read(addr + NKV_HEADER_SIZE + entry->key_len, buf, len) != 0)
        return NKV_ERR_FLASH;
    if (out_len)
        *out_len = len;
#endif
    return NKV_OK;
}

/* ==================== 缓存层 ==================== */
#if NKV_CACHE_ENABLE
/* 查找缓存中的键 */
static nkv_cache_entry_t* cache_find(const char* key)
{
    uint8_t klen;
    if (!validate_key_len(key, &klen))
        return NULL;

    for (uint8_t i = 0; i < NKV_CACHE_SIZE; i++)
    {
        nkv_cache_entry_t* e = &g_nkv.cache.entries[i];
        if (e->valid && e->key_len == klen && memcmp(e->key, key, klen) == 0)
        {
            e->access_count++;
            g_nkv.cache.hit_count++;
            return e;
        }
    }
    g_nkv.cache.miss_count++;
    return NULL;
}

/* 查找LFU替换候选 */
static uint8_t cache_find_lfu(void)
{
    uint8_t  idx = 0;
    uint32_t min = 0xFFFFFFFF;
    for (uint8_t i = 0; i < NKV_CACHE_SIZE; i++)
    {
        if (!g_nkv.cache.entries[i].valid)
            return i;
        if (g_nkv.cache.entries[i].access_count < min)
        {
            min = g_nkv.cache.entries[i].access_count;
            idx = i;
        }
    }
    return idx;
}

/* 更新缓存 */
static void cache_update(const char* key, const void* val, uint8_t len)
{
    uint8_t            klen;
    nkv_cache_entry_t* e = NULL;

    if (!validate_key_len(key, &klen))
        return;

    /* 查找现有条目 */
    for (uint8_t i = 0; i < NKV_CACHE_SIZE; i++)
    {
        if (g_nkv.cache.entries[i].valid && g_nkv.cache.entries[i].key_len == klen &&
            memcmp(g_nkv.cache.entries[i].key, key, klen) == 0)
        {
            e = &g_nkv.cache.entries[i];
            break;
        }
    }

    /* 未找到则使用LFU替换 */
    if (!e)
    {
        e          = &g_nkv.cache.entries[cache_find_lfu()];
        e->key_len = klen;
        memcpy(e->key, key, klen);
        e->access_count = 1;
    }

    e->val_len = len;
    memcpy(e->value, val, len);
    e->valid = 1;
}

/* 移除缓存项 */
static void cache_remove(const char* key)
{
    uint8_t klen;
    if (!validate_key_len(key, &klen))
        return;

    for (uint8_t i = 0; i < NKV_CACHE_SIZE; i++)
    {
        if (g_nkv.cache.entries[i].valid && g_nkv.cache.entries[i].key_len == klen &&
            memcmp(g_nkv.cache.entries[i].key, key, klen) == 0)
        {
            g_nkv.cache.entries[i].valid = 0;
            break;
        }
    }
}
#endif

/* ==================== 第3层：存储管理 — 索引与扇区操作 ==================== */
/* 扇区操作 */
/* 读取扇区头 */
static int read_sector_hdr(uint8_t idx, nkv_sector_hdr_t* hdr)
{
    return g_nkv.flash.read(SECTOR_ADDR(idx), (uint8_t*) hdr, sizeof(nkv_sector_hdr_t));
}

/* 检查扇区是否有效 */
uint8_t nkv_is_sector_valid(uint8_t idx)
{
    nkv_sector_hdr_t hdr;
    if (read_sector_hdr(idx, &hdr) != 0)
        return 0;
    return (hdr.magic == NKV_MAGIC);
}

/* 扫描扇区写入偏移，并清理异常状态 */
static nkv_err_t scan_write_offset(uint8_t idx, uint32_t* out_offset)
{
    uint32_t sector      = SECTOR_ADDR(idx);
    uint32_t sector_size = g_nkv.flash.sector_size;

    uint32_t offset = ALIGNED_HDR_SIZE;
    while (offset <= sector_size - ALIGN(NKV_HEADER_SIZE))
    {
        nkv_entry_t entry;
        if (g_nkv.flash.read(sector + offset, (uint8_t*) &entry, NKV_HEADER_SIZE) != 0)
        {
            return NKV_ERR_FLASH;
        }

        if (entry.state == NKV_STATE_ERASED)
        {
            /* 发现 0xFFFF，进一步确认后面是否全是 0xFF */
            uint8_t   erased;
            uint32_t  remaining = sector_size - offset;
            nkv_err_t err       = check_erased(sector + offset, remaining > 32 ? 32 : remaining, &erased);
            if (err != NKV_OK)
            {
                return err;
            }
            if (erased)
            {
                break;
            }
        }

#if NKV_CLEAN_DIRTY_ON_BOOT
        /* 掉电恢复：清理 WRITING 状态的脏数据（写入中掉电的不完整条目） */
        if (entry.state == NKV_STATE_WRITING)
        {
            nkv_err_t ret = update_entry_state(sector + offset, NKV_STATE_DELETED);
            if (ret != NKV_OK)
            {
                return ret;
            }
        }
#endif

        /* 校验条目字段合法性 */
        if (!ENTRY_VALID(entry))
        {
            NKV_LOG_E("scan: invalid entry at offset %u (key_len=%u, val_len=%u)",
                      (unsigned) offset,
                      entry.key_len,
                      entry.val_len);
            break;
        }

        uint32_t entry_sz = ENTRY_SIZE(entry);
        if (entry_sz < ALIGN(NKV_HEADER_SIZE + NKV_CRC_SIZE) || offset + entry_sz > sector_size)
            break;

        offset += entry_sz;
    }

    *out_offset = offset;
    return NKV_OK;
}

/* 从新扇区向旧扇区查找，同一扇区内最后提交的记录生效（包括删除标记）。
 * 扫描成功但没有匹配项时地址为 0。读失败必须单独返回，GC 不能据此丢弃记录。 */
static nkv_err_t find_key(const char* key, uint32_t* addr, nkv_entry_t* out)
{
    uint8_t key_len;
    *addr = 0;
    if (!validate_key_len(key, &key_len))
        return NKV_ERR_INVALID;

    uint8_t hash = hash_key(key, key_len);
    for (uint8_t i = 0; i < g_nkv.flash.sector_count; i++)
    {
        uint8_t          idx = PREV_SECTOR(g_nkv.active_sector, i);
        nkv_sector_hdr_t hdr;
        if (read_sector_hdr(idx, &hdr) != 0)
            return NKV_ERR_FLASH;
        if (hdr.magic != NKV_MAGIC)
            continue;

        uint32_t sector = SECTOR_ADDR(idx);
        uint32_t offset = ALIGNED_HDR_SIZE;
        while (offset <= g_nkv.flash.sector_size - ALIGN(NKV_HEADER_SIZE))
        {
            nkv_entry_t entry;
            if (g_nkv.flash.read(sector + offset, (uint8_t*) &entry, NKV_HEADER_SIZE) != 0)
                return NKV_ERR_FLASH;
            if (entry.state == NKV_STATE_ERASED || !ENTRY_VALID(entry))
                break;
            uint32_t size = ENTRY_SIZE(entry);
            if (offset + size > g_nkv.flash.sector_size)
                break;

            if ((entry.state == NKV_STATE_VALID || entry.state == NKV_STATE_PRE_DEL) && entry.key_len == key_len &&
                entry.key_hash == hash)
            {
                char tmp[NKV_MAX_KEY_LEN];
                if (g_nkv.flash.read(sector + offset + NKV_HEADER_SIZE, (uint8_t*) tmp, key_len) != 0)
                    return NKV_ERR_FLASH;
                if (memcmp(tmp, key, key_len) == 0)
                {
                    *addr = sector + offset;
                    if (out)
                        *out = entry;
                }
            }
            offset += size;
        }
        if (*addr != 0)
            break;
    }
    return NKV_OK;
}

/* 切换到指定扇区 */
static nkv_err_t switch_to_sector(uint8_t idx)
{
    uint32_t addr = SECTOR_ADDR(idx);

    nkv_err_t err = erase_sector_if_needed(idx);
    if (err != NKV_OK)
    {
        return err;
    }

    nkv_sector_hdr_t hdr     = {.magic = NKV_MAGIC, .seq = g_nkv.sector_seq + 1};
    uint32_t         hdr_len = ALIGN(sizeof(nkv_sector_hdr_t));
    uint8_t          buf[32]; /* 足够容纳对齐后的头 */

    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, &hdr, sizeof(hdr));

    if (g_nkv.flash.write(addr, buf, hdr_len) != 0)
        return NKV_ERR_FLASH;

    g_nkv.active_sector = idx;
    g_nkv.sector_seq    = hdr.seq;
    g_nkv.write_offset  = ALIGNED_HDR_SIZE;
    return NKV_OK;
}

/* 只有成功读取扇区头后，才能判断扇区是否空闲。 */
static nkv_err_t switch_to_free_sector(void)
{
    for (uint8_t i = 1; i < g_nkv.flash.sector_count; i++)
    {
        uint8_t          idx = (g_nkv.active_sector + i) % g_nkv.flash.sector_count;
        nkv_sector_hdr_t hdr;
        if (read_sector_hdr(idx, &hdr) != 0)
            return NKV_ERR_FLASH;
        if (hdr.magic != NKV_MAGIC)
            return switch_to_sector(idx);
    }
    return NKV_ERR_NO_SPACE;
}

/* 迁移条目：从源地址读取原始记录，通过 storage_append_entry 写入目标扇区 */
static nkv_err_t migrate_entry(uint32_t src, const nkv_entry_t* entry)
{
    static uint8_t buf[MAX_ENTRY_SIZE];
    uint32_t       size  = ENTRY_SIZE(*entry);
    uint16_t       state = NKV_STATE_WRITING;

    if (!ENTRY_VALID(*entry) || size > MAX_ENTRY_SIZE)
        return NKV_ERR_INVALID;

    /* 提交后清理旧值可能失败，只有当前查找仍指向源记录时才搬迁。 */
    char key[NKV_MAX_KEY_LEN] = {0};
    if (g_nkv.flash.read(src + NKV_HEADER_SIZE, (uint8_t*) key, entry->key_len) != 0)
    {
        return NKV_ERR_FLASH;
    }
    uint32_t  latest;
    nkv_err_t err = find_key(key, &latest, NULL);
    if (err != NKV_OK || latest != src)
    {
        return err;
    }

    if (g_nkv.flash.read(src, buf, size) != 0)
        return NKV_ERR_FLASH;

    /* 重置状态为 WRITING（源条目可能是 VALID） */
    memcpy(buf, &state, sizeof(state));

    return storage_append_entry(buf, size);
}

/* ==================== 第3层：存储管理 — GC ==================== */

/* 仅扫描条目头。预估时不逐键查找，真实搬迁时再核对最新版本。addr 为 0 表示扫描结束。 */
static nkv_err_t gc_next(uint32_t* offset, uint32_t* addr, nkv_entry_t* entry)
{
    uint32_t sector = SECTOR_ADDR(g_nkv.gc_src_sector);
    *addr           = 0;
    while (*offset <= g_nkv.flash.sector_size - ALIGN(NKV_HEADER_SIZE))
    {
        uint32_t src = sector + *offset;
        if (g_nkv.flash.read(src, (uint8_t*) entry, NKV_HEADER_SIZE) != 0)
        {
            return NKV_ERR_FLASH;
        }
        if (entry->state == NKV_STATE_ERASED)
        {
            break;
        }
        if (!ENTRY_VALID(*entry) || ENTRY_SIZE(*entry) > g_nkv.flash.sector_size - *offset)
        {
            return NKV_ERR_INVALID;
        }
        *offset += ENTRY_SIZE(*entry);
        if (entry->state != NKV_STATE_VALID || entry->val_len == 0)
        {
            continue;
        }

        *addr = src;
        break;
    }
    return NKV_OK;
}

/* 只有确认所有扇区都有效时，才从最旧的非活动扇区启动 GC。 */
static nkv_err_t start_gc(void)
{
    uint8_t  oldest_idx = 0;
    uint16_t oldest_seq = 0;
    uint8_t  found      = 0;

    for (uint8_t i = 0; i < g_nkv.flash.sector_count; i++)
    {
        nkv_sector_hdr_t hdr;
        if (read_sector_hdr(i, &hdr) != 0)
        {
            return NKV_ERR_FLASH;
        }
        if (hdr.magic != NKV_MAGIC)
        {
            return NKV_OK;
        }
        /* 用带符号差值比较，处理序号回绕。 */
        if (i != g_nkv.active_sector && (!found || (int16_t) (oldest_seq - hdr.seq) > 0))
        {
            oldest_seq = hdr.seq;
            oldest_idx = i;
            found      = 1;
        }
    }

    g_nkv.gc_src_sector = oldest_idx;
    g_nkv.gc_src_offset = ALIGNED_HDR_SIZE;

    /* 每轮 GC 开始时先检查空间。搬不完整个源扇区时，避免无效副本挤占可写空间。 */
    uint32_t offset    = ALIGNED_HDR_SIZE;
    uint32_t available = g_nkv.flash.sector_size - g_nkv.write_offset;
    while (1)
    {
        nkv_entry_t entry;
        uint32_t    addr;
        nkv_err_t   err = gc_next(&offset, &addr, &entry);
        if (err != NKV_OK)
        {
            return err;
        }
        if (!addr)
        {
            g_nkv.gc_active = 1;
            return NKV_OK;
        }
        if (ENTRY_SIZE(entry) > available)
        {
            return NKV_ERR_NO_SPACE;
        }
        available -= ENTRY_SIZE(entry);
    }
}

static nkv_err_t run_gc(uint32_t steps)
{
    if (!g_nkv.gc_active)
    {
        nkv_err_t err = start_gc();
        if (err != NKV_OK || !g_nkv.gc_active)
        {
            return err;
        }
    }

    nkv_entry_t entry;
    uint32_t    addr;
    nkv_err_t   err;
    for (uint32_t i = 0; i < steps; i++)
    {
        err = gc_next(&g_nkv.gc_src_offset, &addr, &entry);
        if (err == NKV_OK && !addr)
        {
            /* 只有全部迁移成功才能擦除源扇区。 */
            g_nkv.gc_active = 0;
            if (g_nkv.flash.erase(SECTOR_ADDR(g_nkv.gc_src_sector)) != 0)
            {
                return NKV_ERR_FLASH;
            }
            g_nkv.erase_count[g_nkv.gc_src_sector]++;
            g_nkv.gc_count++;
            return NKV_OK;
        }
        if (err == NKV_OK)
        {
            err = migrate_entry(addr, &entry);
        }
        if (err != NKV_OK)
        {
            g_nkv.gc_active = 0;
            return err;
        }
    }
    return NKV_OK;
}

/* 最后一个空闲扇区开始接收新记录时就回收旧扇区，等写满再启动会失去迁移空间。 */
static nkv_err_t gc_after_write(void)
{
#if NKV_INCREMENTAL_GC
    nkv_err_t err = run_gc(NKV_GC_ENTRIES_PER_WRITE);
#else
    nkv_err_t err = run_gc(UINT32_MAX);
#endif
    /* 新记录已经提交。活数据太多而无法搬迁时保留源扇区，下次申请空间时再报告容量不足。 */
    return err == NKV_ERR_NO_SPACE ? NKV_OK : err;
}

/* ==================== 第3层：存储管理 — 条目追加与空间管理 ==================== */

/**
 * @brief 将已编码的条目追加到活动扇区（两阶段提交：WRITING → VALID）
 * @param buf 已编码的条目缓冲区（state 字段须为 WRITING）
 * @param size 条目大小（已对齐）
 * @return NKV_OK 或错误码
 */
static nkv_err_t storage_append_entry(const uint8_t* buf, uint32_t size)
{
    if (g_nkv.write_offset + size > g_nkv.flash.sector_size)
        return NKV_ERR_NO_SPACE;

    uint32_t dest = SECTOR_ADDR(g_nkv.active_sector) + g_nkv.write_offset;
    if (g_nkv.flash.write(dest, buf, size) != 0)
        return NKV_ERR_FLASH;

    /* WRITING 已经占用了这段 NOR Flash，即使提交状态失败也不能原址重写。 */
    g_nkv.write_offset += size;
    nkv_err_t ret = update_entry_state(dest, NKV_STATE_VALID);
    if (ret != NKV_OK)
    {
        return ret;
    }

    g_nkv.write_count++;
    return NKV_OK;
}

/**
 * @brief 确保活动扇区有足够空间，必要时切换到空闲扇区
 * @param needed 所需字节数
 * @return NKV_OK 空间充足，NKV_ERR_NO_SPACE 无法释放足够空间
 */
static nkv_err_t storage_ensure_space(uint32_t needed)
{
    if (g_nkv.write_offset + needed <= g_nkv.flash.sector_size)
        return NKV_OK;

    nkv_err_t err = switch_to_free_sector();
    if (err != NKV_OK)
        return err;

    if (g_nkv.write_offset + needed > g_nkv.flash.sector_size)
        return NKV_ERR_NO_SPACE;

    return NKV_OK;
}

/* ==================== 第4层：KV API ==================== */

nkv_err_t nkv_internal_init(const nkv_flash_ops_t* ops)
{
    if (!ops || !ops->read || !ops->write || !ops->erase)
        return NKV_ERR_INVALID;
    if (ops->sector_count < 2)
        return NKV_ERR_INVALID;
    if (ops->sector_count > NKV_MAX_TRACKED_SECTORS)
        return NKV_ERR_INVALID;
    if (ops->align == 0 || (ops->align & (ops->align - 1)) != 0 || ops->align > 32)
        return NKV_ERR_INVALID;

    /* 写入原子性断言：对齐值必须 >= 2 字节（状态字段大小），以保证状态更新的原子性 */
    NKV_ASSERT(ops->align >= sizeof(uint16_t) && "align < sizeof(state), atomic write not guaranteed");

    /* 断言：最大条目大小不能超过扇区大小的一半（确保 GC 迁移空间） */
    NKV_ASSERT((uint32_t) NKV_HEADER_SIZE + NKV_MAX_KEY_LEN + NKV_MAX_VALUE_LEN + NKV_CRC_SIZE + ops->align <=
                   ops->sector_size / 2 &&
               "max_entry > sector_size/2, config invalid");

    memset(&g_nkv, 0, sizeof(nkv_instance_t));
    g_nkv.flash = *ops;
    return NKV_OK;
}

nkv_err_t nkv_scan(void)
{
    if (g_nkv.initialized)
        return NKV_OK;

    uint8_t  found = 0, active_idx = 0;
    uint16_t max_seq = 0;

    for (uint8_t i = 0; i < g_nkv.flash.sector_count; i++)
    {
        nkv_sector_hdr_t hdr;
        if (read_sector_hdr(i, &hdr) != 0)
        {
            return NKV_ERR_FLASH;
        }
        if (hdr.magic == NKV_MAGIC)
        {
            /*
             * 序号回绕处理：使用带符号差值比较
             * 当 seq 从 0xFFFF 溢出到 0x0000 时，差值的最高位会正确反映新旧关系。
             * 例如：max_seq=0xFFFE, hdr.seq=0x0001
             *   (int16_t)(0x0001 - 0xFFFE) = 3 > 0 → 正确识别新扇区
             */
            if (!found || (int16_t) (hdr.seq - max_seq) > 0)
            {
                max_seq    = hdr.seq;
                active_idx = i;
                found      = 1;
            }
        }
    }

    if (!found)
    {
        /* 没有 KV 扇区头时，只有全空白分区可以自动初始化。 */
        uint8_t   erased;
        nkv_err_t err = check_erased(g_nkv.flash.base, g_nkv.flash.sector_size * g_nkv.flash.sector_count, &erased);
        if (err != NKV_OK)
        {
            return err;
        }
        return erased ? initialize_blank_storage() : NKV_ERR_INVALID;
    }

    nkv_err_t err = scan_write_offset(active_idx, &g_nkv.write_offset);
    if (err != NKV_OK)
    {
        return err;
    }

    g_nkv.active_sector = active_idx;
    g_nkv.sector_seq    = max_seq;
    g_nkv.initialized   = 1;

    /* 扫描完成后检查并同步默认值 */
    err = nkv_sync_version();
    if (err == NKV_ERR_FLASH)
    {
        g_nkv.initialized = 0;
        return err;
    }
    return NKV_OK;
}

nkv_err_t nkv_format(void)
{
    for (uint8_t i = 0; i < g_nkv.flash.sector_count; i++)
    {
        nkv_err_t err = erase_sector_if_needed(i);
        if (err != NKV_OK)
        {
            return err;
        }
    }
    return initialize_blank_storage();
}

static nkv_err_t initialize_blank_storage(void)
{
    /* 清零擦除计数 */
    memset(g_nkv.erase_count, 0, sizeof(g_nkv.erase_count));

    /* 清零统计计数 */
    g_nkv.gc_count    = 0;
    g_nkv.write_count = 0;

    nkv_sector_hdr_t hdr     = {.magic = NKV_MAGIC, .seq = 1};
    uint32_t         hdr_len = ALIGN(sizeof(hdr));
    uint8_t          buf[32];

    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, &hdr, sizeof(hdr));

    if (g_nkv.flash.write(SECTOR_ADDR(0), buf, hdr_len) != 0)
        return NKV_ERR_FLASH;

    g_nkv.active_sector = 0;
    g_nkv.sector_seq    = 1;
    g_nkv.write_offset  = ALIGNED_HDR_SIZE;
    g_nkv.initialized   = 1;

#if NKV_CACHE_ENABLE
    nkv_cache_clear();
#endif

    g_nkv.gc_active = 0;

    return NKV_OK;
}

/* 更新条目状态（保留 key_len 和 val_len） */
static nkv_err_t update_entry_state(uint32_t addr, uint16_t state)
{
    static uint8_t buf[32];

    /* 先读取原有数据，保留 key_len 和 val_len */
    if (g_nkv.flash.read(addr, buf, g_nkv.flash.align) != 0)
        return NKV_ERR_FLASH;

    /* 只更新 state 字段 */
    memcpy(buf, &state, sizeof(state));

    return (g_nkv.flash.write(addr, buf, g_nkv.flash.align) == 0) ? NKV_OK : NKV_ERR_FLASH;
}

nkv_err_t nkv_set(const char* key, const void* value, uint8_t len)
{
    if (!g_nkv.initialized || !key)
        return NKV_ERR_INVALID;
#if NKV_MAX_VALUE_LEN < UINT8_MAX
    if (len > NKV_MAX_VALUE_LEN)
    {
        return NKV_ERR_INVALID;
    }
#endif
    if (len > 0 && !value)
        return NKV_ERR_INVALID;

    uint8_t key_len;
    if (!validate_key_len(key, &key_len))
        return NKV_ERR_INVALID;

    /* 1. 查找旧条目（第3层：索引） */
    nkv_entry_t old_entry;
    uint32_t    old_addr;
    nkv_err_t   err = find_key(key, &old_addr, &old_entry);
    if (err != NKV_OK)
        return err;
    uint8_t is_update = (old_addr != 0 && old_entry.val_len > 0);

#if NKV_SKIP_UNCHANGED
    /* 值未变化则跳过写入，减少Flash磨损 */
    if (is_update && old_entry.val_len == len)
    {
        uint8_t old_val[NKV_MAX_VALUE_LEN];
        if (nkv_record_read_value(old_addr, &old_entry, old_val, sizeof(old_val), NULL) == NKV_OK)
        {
            if (memcmp(old_val, value, len) == 0)
                return NKV_OK; /* 值相同，跳过写入 */
        }
    }
#endif

    /* 2. 编码新条目（第2层：Record 编码） */
    static uint8_t buf[MAX_ENTRY_SIZE];
    uint32_t       entry_size = nkv_record_encode(buf, key, key_len, value, len);

    NKV_ASSERT(entry_size <= g_nkv.flash.sector_size - ALIGNED_HDR_SIZE && "entry_size exceeds sector capacity");

    /* 3. 确保空间（第3层：存储管理） */
    err = storage_ensure_space(entry_size);
    if (err != NKV_OK)
        return err;

    /* 4. 追加新条目。新值提交成功前不触碰旧值，保证失败更新不会破坏旧数据。 */
    err = storage_append_entry(buf, entry_size);
    if (err != NKV_OK)
        return err;

#if NKV_CACHE_ENABLE
    if (len > 0)
        cache_update(key, value, len);
    else
        cache_remove(key);
#endif

    /* 5. 新条目已经 VALID 后，再清理旧条目。若此处失败，查找和 GC 仍会保留最新值。 */
    if (is_update)
    {
        nkv_err_t st = update_entry_state(old_addr, NKV_STATE_DELETED);
        if (st != NKV_OK)
            return st;
    }

    return gc_after_write();
}

nkv_err_t nkv_get(const char* key, void* buf, uint8_t size, uint8_t* out_len)
{
    if (!g_nkv.initialized || !key || !buf)
        return NKV_ERR_INVALID;

#if NKV_CACHE_ENABLE
    nkv_cache_entry_t* cached = cache_find(key);
    if (cached)
    {
        uint8_t len = (cached->val_len < size) ? cached->val_len : size;
        memcpy(buf, cached->value, len);
        if (out_len)
            *out_len = len;
        return NKV_OK;
    }
#endif

    /* 第3层：查找键 */
    nkv_entry_t entry;
    uint32_t    addr;
    nkv_err_t   err = find_key(key, &addr, &entry);
    if (err != NKV_OK)
        return err;
    if (addr == 0 || entry.val_len == 0)
        return NKV_ERR_NOT_FOUND;
    if (!ENTRY_VALID(entry))
        return NKV_ERR_INVALID;

    /* 第2层：读取并解码 value */
    err = nkv_record_read_value(addr, &entry, buf, size, out_len);
    if (err != NKV_OK)
        return err;

#if NKV_CACHE_ENABLE
    if (entry.val_len <= size)
        cache_update(key, buf, entry.val_len);
#endif

    return NKV_OK;
}

nkv_err_t nkv_del(const char* key)
{
    if (!key)
        return NKV_ERR_INVALID;
#if NKV_CACHE_ENABLE
    cache_remove(key);
#endif
    return nkv_set(key, NULL, 0);
}

uint8_t nkv_exists(const char* key)
{
    if (!g_nkv.initialized || !key)
        return 0;
    nkv_entry_t entry;
    uint32_t    addr;
    return find_key(key, &addr, &entry) == NKV_OK && addr != 0 && entry.val_len > 0;
}

/**
 * @brief 遍历所有有效的键值对
 * @param cb 回调函数，返回 0 继续遍历，非 0 停止
 * @param ctx 用户上下文指针，传递给回调函数
 * @return NKV_OK 成功，NKV_ERR_INVALID 参数无效，读取或校验失败返回对应错误码
 *
 * @details 只回调与查找结果地址相同的记录，旧记录与删除标记均跳过。
 *          相同键只回调一次（最新值）。回调返回非 0 时提前终止。
 */
nkv_err_t nkv_foreach(nkv_foreach_fn cb, void* ctx)
{
    if (!g_nkv.initialized || !cb)
        return NKV_ERR_INVALID;

    char    key_buf[NKV_MAX_KEY_LEN];
    uint8_t val_buf[NKV_MAX_VALUE_LEN];

    /* 按 find_key 的顺序遍历：从 active_sector 开始向旧扇区扫描 */
    for (uint8_t i = 0; i < g_nkv.flash.sector_count; i++)
    {
        uint8_t          idx = PREV_SECTOR(g_nkv.active_sector, i);
        nkv_sector_hdr_t hdr;
        if (read_sector_hdr(idx, &hdr) != 0)
            return NKV_ERR_FLASH;
        if (hdr.magic != NKV_MAGIC)
            continue;

        uint32_t sector = SECTOR_ADDR(idx);
        uint32_t offset = ALIGNED_HDR_SIZE;

        while (offset <= g_nkv.flash.sector_size - ALIGN(NKV_HEADER_SIZE))
        {
            nkv_entry_t entry;
            if (g_nkv.flash.read(sector + offset, (uint8_t*) &entry, NKV_HEADER_SIZE) != 0)
                return NKV_ERR_FLASH;
            if (entry.state == NKV_STATE_ERASED)
                break;

            if (!ENTRY_VALID(entry))
                break;

            uint32_t entry_size = ENTRY_SIZE(entry);
            if (offset + entry_size > g_nkv.flash.sector_size)
                break;

            /* 仅处理有效且有值的条目 */
            if (entry.state == NKV_STATE_VALID && entry.val_len > 0)
            {
                if (g_nkv.flash.read(sector + offset + NKV_HEADER_SIZE, (uint8_t*) key_buf, entry.key_len) != 0)
                    return NKV_ERR_FLASH;
                key_buf[entry.key_len] = '\0';

                uint32_t  latest;
                nkv_err_t err = find_key(key_buf, &latest, NULL);
                if (err != NKV_OK)
                    return err;
                if (latest == sector + offset)
                {
                    err = nkv_record_read_value(latest, &entry, val_buf, sizeof(val_buf), NULL);
                    if (err != NKV_OK)
                        return err;
                    if (cb(key_buf, val_buf, entry.val_len, ctx) != 0)
                        return NKV_OK;
                }
            }
            offset += entry_size;
        }
    }

    return NKV_OK;
}

void nkv_get_usage(uint32_t* used, uint32_t* total)
{
    if (used)
        *used = g_nkv.write_offset;
    if (total)
        *total = g_nkv.flash.sector_size * g_nkv.flash.sector_count;
}

/**
 * @brief 获取详细的存储统计信息
 * @param stats 统计信息输出结构体
 */
void nkv_get_stats(nkv_stats_t* stats)
{
    if (!stats)
        return;

    /* 直接字段赋值 */
    stats->used_bytes    = g_nkv.write_offset;
    stats->total_bytes   = g_nkv.flash.sector_size * g_nkv.flash.sector_count;
    stats->active_sector = g_nkv.active_sector;
    stats->sector_seq    = g_nkv.sector_seq;
    stats->gc_count      = g_nkv.gc_count;
    stats->write_count   = g_nkv.write_count;

    /* 扫描统计 */
    stats->valid_sectors   = 0;
    stats->free_sectors    = 0;
    stats->valid_entries   = 0;
    stats->deleted_entries = 0;

    for (uint8_t i = 0; i < g_nkv.flash.sector_count; i++)
    {
        if (nkv_is_sector_valid(i))
            stats->valid_sectors++;
        else
            stats->free_sectors++;

        /* 遍历扇区统计条目 */
        uint32_t sector = SECTOR_ADDR(i);
        uint32_t offset = ALIGNED_HDR_SIZE;

        while (offset <= g_nkv.flash.sector_size - ALIGN(NKV_HEADER_SIZE))
        {
            nkv_entry_t entry;
            if (g_nkv.flash.read(sector + offset, (uint8_t*) &entry, NKV_HEADER_SIZE) != 0)
                break;
            if (entry.state == NKV_STATE_ERASED)
                break;
            if (!ENTRY_VALID(entry))
                break;

            if (entry.state == NKV_STATE_VALID)
                stats->valid_entries++;
            else if (entry.state == NKV_STATE_DELETED)
                stats->deleted_entries++;

            offset += ENTRY_SIZE(entry);
        }
    }
}

#if NKV_INCREMENTAL_GC
uint8_t nkv_gc_step(uint8_t steps)
{
    if (!g_nkv.initialized)
        return 0;
    return run_gc(steps) == NKV_OK && g_nkv.gc_active;
}

uint8_t nkv_gc_active(void)
{
    return g_nkv.gc_active;
}
#endif

#if NKV_CACHE_ENABLE
void nkv_cache_stats(nkv_cache_stats_t* stats)
{
    if (!stats)
        return;
    stats->hit_count  = g_nkv.cache.hit_count;
    stats->miss_count = g_nkv.cache.miss_count;
    uint32_t total    = stats->hit_count + stats->miss_count;
    stats->hit_rate   = (total > 0) ? ((float) stats->hit_count / total * 100.0f) : 0.0f;
}

void nkv_cache_clear(void)
{
    memset(&g_nkv.cache, 0, sizeof(g_nkv.cache));
}
#endif

/* ==================== 磨损均衡统计API ==================== */

/**
 * @brief 获取磨损均衡统计信息
 * @param stats 输出统计结构体
 * @details 统计各扇区擦除次数、总擦除次数、最大/最小擦除次数
 */
void nkv_get_wear_stats(nkv_wear_stats_t* stats)
{
    if (!stats)
        return;

    memset(stats, 0, sizeof(nkv_wear_stats_t));

    for (uint8_t i = 0; i < g_nkv.flash.sector_count; i++)
    {
        stats->erase_count[i] = g_nkv.erase_count[i];
        stats->total_erases += g_nkv.erase_count[i];
        if (g_nkv.erase_count[i] > stats->max_erase)
            stats->max_erase = g_nkv.erase_count[i];
        if (i == 0 || g_nkv.erase_count[i] < stats->min_erase)
            stats->min_erase = g_nkv.erase_count[i];
    }
}

/* ==================== 第4层：默认值同步 ==================== */

static nkv_err_t nkv_sync_version(void)
{
    if (!g_nkv.initialized)
    {
        return NKV_OK;
    }

    uint32_t  saved_ver = 0;
    nkv_err_t err       = nkv_get(NKV_VER_KEY, &saved_ver, sizeof(saved_ver), NULL);
    if (err != NKV_OK && err != NKV_ERR_NOT_FOUND)
    {
        return err;
    }

    if (err == NKV_ERR_NOT_FOUND || saved_ver != NKV_SETTING_VER)
    {
        NKV_LOG_I("Config version changed: %d -> %d, syncing defaults...", (int) saved_ver, NKV_SETTING_VER);

        /* 调用用户迁移回调 */
        if (g_nkv.migrate_cb)
        {
            nkv_err_t cb_err = g_nkv.migrate_cb(saved_ver, NKV_SETTING_VER);
            if (cb_err != NKV_OK)
            {
                NKV_LOG_E("Migration callback failed: %d", cb_err);
            }
        }

        /* 同步 KV 默认值 */
        if (g_nkv.defaults)
        {
            for (uint16_t i = 0; i < g_nkv.default_count; i++)
            {
                const nkv_default_t* def = &g_nkv.defaults[i];
                if (!def->key)
                {
                    continue;
                }
                uint32_t    addr;
                nkv_entry_t entry;
                err = find_key(def->key, &addr, &entry);
                if (err != NKV_OK)
                {
                    return err;
                }
                if (!addr || !entry.val_len)
                {
                    err = nkv_set(def->key, def->value, def->len);
                    if (err != NKV_OK)
                    {
                        return err;
                    }
                }
            }
        }

        uint32_t new_ver = NKV_SETTING_VER;
        return nkv_set(NKV_VER_KEY, &new_ver, sizeof(new_ver));
    }
    return NKV_OK;
}

/* ==================== 第4层：默认值API ==================== */

void nkv_set_migrate_cb(nkv_migrate_fn cb)
{
    g_nkv.migrate_cb = cb;
}

void nkv_set_defaults(const nkv_default_t* defs, uint16_t count)
{
    g_nkv.defaults      = defs;
    g_nkv.default_count = count;

    nkv_sync_version();
}

const nkv_default_t* nkv_find_default(const char* key)
{
    if (!key || !g_nkv.defaults)
        return NULL;
    uint8_t klen;
    if (!validate_key_len(key, &klen))
        return NULL;

    for (uint16_t i = 0; i < g_nkv.default_count; i++)
    {
        const nkv_default_t* d = &g_nkv.defaults[i];
        uint8_t              def_len;
        if (d->key && validate_key_len(d->key, &def_len) && def_len == klen && memcmp(d->key, key, klen) == 0)
            return d;
    }
    return NULL;
}

nkv_err_t nkv_get_default(const char* key, void* buf, uint8_t size, uint8_t* out_len)
{
    if (!key || !buf)
        return NKV_ERR_INVALID;

    nkv_err_t err = nkv_get(key, buf, size, out_len);
    if (err != NKV_ERR_NOT_FOUND)
        return err;

    const nkv_default_t* def = nkv_find_default(key);
    if (def)
    {
        uint8_t len = (def->len < size) ? def->len : size;
        memcpy(buf, def->value, len);
        if (out_len)
            *out_len = len;
        return NKV_OK;
    }
    return NKV_ERR_NOT_FOUND;
}

nkv_err_t nkv_reset_key(const char* key)
{
    if (!key)
        return NKV_ERR_INVALID;
    const nkv_default_t* def = nkv_find_default(key);
    if (!def)
        return NKV_ERR_NOT_FOUND;
    return nkv_set(key, def->value, def->len);
}

nkv_err_t nkv_reset_all(void)
{
    if (!g_nkv.defaults)
        return NKV_ERR_INVALID;

    for (uint16_t i = 0; i < g_nkv.default_count; i++)
    {
        const nkv_default_t* d = &g_nkv.defaults[i];
        if (d->key && d->value && d->len > 0)
        {
            nkv_err_t err = nkv_set(d->key, d->value, d->len);
            if (err != NKV_OK)
                return err;
        }
    }
    return NKV_OK;
}

nkv_instance_t* nkv_get_instance(void)
{
    return &g_nkv;
}

/* ==================== 批量操作 ==================== */

nkv_err_t nkv_set_multi(const nkv_batch_item_t* items, uint8_t count)
{
    if (!g_nkv.initialized || !items || count == 0)
        return NKV_ERR_INVALID;

    /* 参数校验 */
    for (uint8_t i = 0; i < count; i++)
    {
        if (!items[i].key)
            return NKV_ERR_INVALID;
#if NKV_MAX_VALUE_LEN < UINT8_MAX
        if (items[i].len > NKV_MAX_VALUE_LEN)
        {
            return NKV_ERR_INVALID;
        }
#endif
        if (items[i].len > 0 && !items[i].value)
            return NKV_ERR_INVALID;

        uint8_t key_len;
        if (!validate_key_len(items[i].key, &key_len))
            return NKV_ERR_INVALID;
    }

    /* 计算实际需要写入的空间（考虑 NKV_SKIP_UNCHANGED 优化） */
    nkv_err_t err;
    uint32_t  total_size = 0;
    for (uint8_t i = 0; i < count; i++)
    {
        uint8_t     key_len;
        nkv_entry_t old_entry;
        uint32_t    old_addr;
        err = find_key(items[i].key, &old_addr, &old_entry);
        if (err != NKV_OK)
            return err;
        uint8_t is_update = (old_addr != 0 && old_entry.val_len > 0);

        if (!validate_key_len(items[i].key, &key_len))
            return NKV_ERR_INVALID;

        /* 检查是否需要写入（值是否变化） */
#if NKV_SKIP_UNCHANGED
        if (is_update && old_entry.val_len == items[i].len)
        {
            uint8_t old_val[NKV_MAX_VALUE_LEN];
            if (nkv_record_read_value(old_addr, &old_entry, old_val, sizeof(old_val), NULL) == NKV_OK)
            {
                if (memcmp(old_val, items[i].value, items[i].len) == 0)
                    continue; /* 值相同，跳过此条目 */
            }
        }
#endif
        total_size += ALIGN(NKV_HEADER_SIZE + key_len + items[i].len + NKV_CRC_SIZE);
    }

    /* 确保总空间（如果所有条目都跳过，则无需申请空间） */
    if (total_size > 0)
    {
        err = storage_ensure_space(total_size);
        if (err != NKV_OK)
            return err;
    }

    /* 批量写入 */
    for (uint8_t i = 0; i < count; i++)
    {
        uint8_t     key_len;
        nkv_entry_t old_entry;
        uint32_t    old_addr;
        err = find_key(items[i].key, &old_addr, &old_entry);
        if (err != NKV_OK)
            return err;
        uint8_t is_update = (old_addr != 0 && old_entry.val_len > 0);

        if (!validate_key_len(items[i].key, &key_len))
            return NKV_ERR_INVALID;

        /* 检查值是否变化 */
#if NKV_SKIP_UNCHANGED
        if (is_update && old_entry.val_len == items[i].len)
        {
            uint8_t old_val[NKV_MAX_VALUE_LEN];
            if (nkv_record_read_value(old_addr, &old_entry, old_val, sizeof(old_val), NULL) == NKV_OK)
            {
                if (memcmp(old_val, items[i].value, items[i].len) == 0)
                    continue; /* 值相同，跳过 */
            }
        }
#endif

        /* 编码并写入 */
        static uint8_t buf[MAX_ENTRY_SIZE];
        uint32_t       entry_size = nkv_record_encode(buf, items[i].key, key_len, items[i].value, items[i].len);

        /* 追加新条目。提交成功前不改旧条目，保证失败更新不会破坏旧值。 */
        err = storage_append_entry(buf, entry_size);
        if (err != NKV_OK)
            return err;

#if NKV_CACHE_ENABLE
        if (items[i].len > 0)
            cache_update(items[i].key, items[i].value, items[i].len);
        else
            cache_remove(items[i].key);
#endif

        /* 新条目已经 VALID 后，再清理旧条目。 */
        if (is_update)
        {
            err = update_entry_state(old_addr, NKV_STATE_DELETED);
            if (err != NKV_OK)
                return err;
        }
    }

    return gc_after_write();
}

nkv_err_t nkv_get_multi(const char** keys, uint8_t key_count, nkv_batch_item_t* out_items, uint8_t* out_count)
{
    if (!g_nkv.initialized || !keys || key_count == 0 || !out_items || !out_count)
        return NKV_ERR_INVALID;

    *out_count            = 0;
    uint8_t success_count = 0;

    for (uint8_t i = 0; i < key_count; i++)
    {
        if (!keys[i])
            continue;

        nkv_entry_t entry;
        uint32_t    addr;
        nkv_err_t   lookup = find_key(keys[i], &addr, &entry);
        if (lookup == NKV_ERR_INVALID)
            continue;
        if (lookup != NKV_OK)
            return lookup;
        if (addr == 0 || entry.val_len == 0)
            continue;
        if (!ENTRY_VALID(entry))
            continue;

        /* 读取值到输出缓冲区（每个条目独立存储） */
        if (!out_items[success_count].value || out_items[success_count].len < entry.val_len)
            continue;

        nkv_err_t err = nkv_record_read_value(addr,
                                              &entry,
                                              (void*) out_items[success_count].value,
                                              out_items[success_count].len,
                                              NULL);
        if (err != NKV_OK)
            continue;

        /* 填充输出结构 */
        out_items[success_count].key = keys[i];
        out_items[success_count].len = entry.val_len;
        success_count++;

        if (success_count >= key_count)
            break;
    }

    *out_count = success_count;
    return (success_count > 0) ? NKV_OK : NKV_ERR_NOT_FOUND;
}

#if NKV_NS_ENABLE
/* 构建完整 key: "ns:key" */
static uint8_t build_ns_key(const char* ns, const char* key, char* out, uint8_t out_size)
{
    uint8_t ns_len;
    uint8_t key_len;

    if (!validate_ns_len(ns, &ns_len) || !validate_key_len(key, &key_len))
        return 0;
    if (key_len >= NKV_MAX_KEY_LEN - ns_len - 1)
        return 0;
    if (ns_len + 1 + key_len + 1 > out_size)
        return 0;

    memcpy(out, ns, ns_len);
    out[ns_len] = NKV_NS_SEPARATOR;
    memcpy(out + ns_len + 1, key, key_len);
    out[ns_len + 1 + key_len] = '\0';
    return ns_len + 1 + key_len;
}

nkv_err_t nkv_set_ns(const char* ns, const char* key, const void* value, uint8_t len)
{
    if (!ns || !key)
        return NKV_ERR_INVALID;

    char full_key[NKV_MAX_KEY_LEN];
    if (!build_ns_key(ns, key, full_key, sizeof(full_key)))
        return NKV_ERR_INVALID;

    return nkv_set(full_key, value, len);
}

nkv_err_t nkv_get_ns(const char* ns, const char* key, void* buf, uint8_t size, uint8_t* out_len)
{
    if (!ns || !key || !buf)
        return NKV_ERR_INVALID;

    char full_key[NKV_MAX_KEY_LEN];
    if (!build_ns_key(ns, key, full_key, sizeof(full_key)))
        return NKV_ERR_INVALID;

    return nkv_get(full_key, buf, size, out_len);
}

nkv_err_t nkv_del_ns(const char* ns, const char* key)
{
    if (!ns || !key)
        return NKV_ERR_INVALID;

    char full_key[NKV_MAX_KEY_LEN];
    if (!build_ns_key(ns, key, full_key, sizeof(full_key)))
        return NKV_ERR_INVALID;

    return nkv_del(full_key);
}

/* 命名空间删除上下文 */
typedef struct
{
    char    keys[NKV_FOREACH_MAX_KEYS][NKV_MAX_KEY_LEN];
    uint8_t count;
} ns_del_ctx_t;

/* 收集命名空间 key 的回调 */
static uint8_t ns_collect_keys_cb(const char* key, const void* value, uint8_t val_len, void* ctx)
{
    (void) value;
    (void) val_len;
    ns_del_ctx_t* del_ctx = (ns_del_ctx_t*) ctx;

    if (del_ctx->count >= NKV_FOREACH_MAX_KEYS)
        return 1; /* 停止收集，缓冲区已满 */

    memcpy(del_ctx->keys[del_ctx->count], key, strlen(key) + 1);
    del_ctx->count++;
    return 0; /* 继续收集 */
}

nkv_err_t nkv_del_ns_all(const char* ns)
{
    if (!ns)
        return NKV_ERR_INVALID;

    uint8_t ns_len;
    if (!validate_ns_len(ns, &ns_len))
        return NKV_ERR_INVALID;

    /* 第一阶段：收集所有匹配的 key（不在遍历中修改） */
    ns_del_ctx_t del_ctx = {0};
    nkv_err_t    err     = nkv_foreach_ns(ns, ns_collect_keys_cb, &del_ctx);

    if (err != NKV_OK)
        return err;
    if (del_ctx.count == 0)
        return NKV_ERR_NOT_FOUND;

    /* 第二阶段：批量删除收集到的 key */
    nkv_err_t result = NKV_ERR_NOT_FOUND;
    for (uint8_t i = 0; i < del_ctx.count; i++)
    {
        err = nkv_del_ns(ns, del_ctx.keys[i]);
        if (err == NKV_OK)
            result = NKV_OK;
    }

    return result;
}

uint8_t nkv_exists_ns(const char* ns, const char* key)
{
    if (!ns || !key)
        return 0;

    char full_key[NKV_MAX_KEY_LEN];
    if (!build_ns_key(ns, key, full_key, sizeof(full_key)))
        return 0;

    return nkv_exists(full_key);
}

/* 命名空间遍历回调上下文 */
typedef struct
{
    const char*       ns;
    uint8_t           ns_len;
    nkv_ns_foreach_fn user_cb;
    void*             user_ctx;
} ns_foreach_ctx_t;

/* 内部回调：过滤命名空间 */
static uint8_t ns_foreach_filter(const char* key, const void* value, uint8_t val_len, void* ctx)
{
    ns_foreach_ctx_t* ns_ctx = (ns_foreach_ctx_t*) ctx;

    /* 检查是否匹配命名空间前缀 */
    uint8_t key_len;
    if (!validate_key_len(key, &key_len))
        return 0;
    if (key_len <= ns_ctx->ns_len + 1)
        return 0; /* 继续遍历 */
    if (memcmp(key, ns_ctx->ns, ns_ctx->ns_len) != 0 || key[ns_ctx->ns_len] != NKV_NS_SEPARATOR)
        return 0; /* 继续遍历 */

    /* 提取短 key（去掉命名空间前缀） */
    const char* short_key = key + ns_ctx->ns_len + 1;

    /* 调用用户回调 */
    return ns_ctx->user_cb(short_key, value, val_len, ns_ctx->user_ctx);
}

nkv_err_t nkv_foreach_ns(const char* ns, nkv_ns_foreach_fn cb, void* ctx)
{
    if (!g_nkv.initialized || !ns || !cb)
        return NKV_ERR_INVALID;

    uint8_t ns_len;
    if (!validate_ns_len(ns, &ns_len))
        return NKV_ERR_INVALID;

    ns_foreach_ctx_t ns_ctx = {.ns = ns, .ns_len = ns_len, .user_cb = cb, .user_ctx = ctx};

    return nkv_foreach(ns_foreach_filter, &ns_ctx);
}
#endif
