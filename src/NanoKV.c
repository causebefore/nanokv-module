/**
 * @file NanoKV.c
 * @brief NanoKV 1.0，v5 双区追加存储、RAM 地址索引与协作式回收
 */

#include "NanoKV.h"

#include <stddef.h>
#include <string.h>

static nkv_instance_t g_nkv;

#define NKV_VER_KEY         "__nkv_ver__"
#define AREA_MAGIC          0x35564B4Eu /* NKV5 */
#define SECTOR_ADDR(i)      (g_nkv.flash.base + (i) * g_nkv.flash.sector_size)
#define ACTIVE_BASE         SECTOR_ADDR(g_nkv.active_sector)
#define AREA_SECTORS        (g_nkv.flash.sector_count / 2u)
#define ALIGN(x)            (((x) + (g_nkv.flash.align - 1U)) & ~(g_nkv.flash.align - 1U))
#define AREA_HEAD           (g_nkv.flash.align == 32 ? 64u : NKV_AREA_HDR_SIZE)
#define META_SIZE           (g_nkv.flash.align > NKV_HEADER_SIZE ? g_nkv.flash.align : NKV_HEADER_SIZE)
#define BLOCK_HEAD          (META_SIZE + 2u * g_nkv.flash.align)
#define BLOCK_ADDR(base, n) ((base) + AREA_HEAD + (n) * BLOCK_HEAD)
#define DATA_SIZE(k, v)     ALIGN((k) + (v) + NKV_CRC_SIZE)
#define ENTRY_SIZE(e)       (BLOCK_HEAD + DATA_SIZE((e).key_len, (e).val_len))
#define MAX_DATA_SIZE       ((NKV_MAX_KEY_LEN - 1u + NKV_MAX_VALUE_LEN + NKV_CRC_SIZE + 31u) & ~31u)
#define MAX_RECORD          (BLOCK_HEAD + DATA_SIZE(NKV_MAX_KEY_LEN - 1u, NKV_MAX_VALUE_LEN))
#define AVAILABLE           (g_nkv.data_offset - g_nkv.write_offset)
#define USER_COUNT          (g_nkv.index_count - g_nkv.has_version)
#if NKV_IMMEDIATE_ENABLE
    #define IMMEDIATE_SIZE (BLOCK_HEAD + DATA_SIZE(NKV_MAX_KEY_LEN - 1u, NKV_IMMEDIATE_MAX_VALUE))
    #define RESERVE        (NKV_IMMEDIATE_RESERVE > IMMEDIATE_SIZE ? NKV_IMMEDIATE_RESERVE : IMMEDIATE_SIZE)
#else
    #define RESERVE        0u
    #define IMMEDIATE_SIZE 0u
#endif
/* 分别保留头/数据分界、换区后下一条最大写、紧急追加及其下次迁移空间。 */
#define NORMAL_LIMIT (g_nkv.area_size - AREA_HEAD - BLOCK_HEAD - MAX_RECORD - RESERVE - IMMEDIATE_SIZE)

typedef struct
{
    uint32_t magic;
    uint32_t seq;
    uint32_t area_size;
    uint8_t  align;
    uint8_t  sector_count;
    uint16_t crc;
} nkv_area_hdr_t;

_Static_assert(sizeof(nkv_area_hdr_t) == 16, "unexpected area header layout");
_Static_assert(sizeof(nkv_entry_t) == NKV_HEADER_SIZE, "unexpected entry layout");
_Static_assert(sizeof(nkv_index_t) == 8 && NKV_INDEX_SIZE > 0 && NKV_INDEX_SIZE < UINT16_MAX - 1u,
               "invalid index configuration");

typedef enum
{
    JOB_IDLE,
    JOB_SCAN_AREA,
    JOB_SCAN_BLANK,
    JOB_SCAN_BLOCK,
    JOB_INIT_PREPARE,
    JOB_INIT_COMMIT,
    JOB_LOOKUP,
    JOB_ERASE,
    JOB_PREPARE,
    JOB_COPY,
    JOB_COPY_DATA,
    JOB_COPY_VALID,
    JOB_SWITCH,
    JOB_WRITE,
    JOB_DATA,
    JOB_COMMIT,
    JOB_CLEAN
} nkv_phase_t;

typedef struct
{
    nkv_phase_t phase;
    nkv_err_t   result;
    uint32_t    cursor; /* 回收时的源索引 */
    uint32_t    dest_offset;
    uint32_t    old_header;
    nkv_entry_t entry;
    uint16_t    slot;
    uint16_t    size; /* 0 表示单独执行 GC */
    uint8_t     dest;
    uint8_t     erase_idx;
    uint8_t     found;
#if NKV_IMMEDIATE_ENABLE
    uint8_t immediate;
#endif
#if NKV_JOB_CALLBACK_ENABLE
    uint8_t notify; /* 外部请求类型。内部换区不改变原请求，0 表示不通知 */
#endif
    char    key[NKV_MAX_KEY_LEN];
    uint8_t record[MAX_DATA_SIZE]; /* 跨调用持有待写数据，换区不借用此缓冲区 */
} nkv_job_t;

static nkv_job_t g_job;
#if NKV_JOB_CALLBACK_ENABLE
/* 独立于挂载状态，允许在 nkv_init_async 之前注册。 */
static nkv_job_callback_t g_job_callback;
#endif
static uint8_t   g_buf[MAX_DATA_SIZE < 96u ? 96u : MAX_DATA_SIZE]; /* 读校验、搬迁、区头临时空间，单实例不可重入 */
static nkv_err_t run_job(void);

/* ==================== Flash 辅助 ==================== */

/* 计算MODBUS CRC16校验值 */
static uint16_t calc_crc16(const uint8_t* data, uint32_t len)
{
    uint16_t crc = 0xFFFF;
    for (uint32_t i = 0; i < len; i++)
    {
        crc ^= data[i];
        for (uint8_t j = 0; j < 8; j++)
        {
            crc = (crc & 1) ? ((crc >> 1) ^ 0xA001) : (crc >> 1);
        }
    }
    return crc;
}

/* 计算键哈希值(用于GC加速) */
static uint8_t hash_key(const char* key, uint8_t len)
{
    uint16_t hash = 0;
    for (uint8_t i = 0; i < len; i++)
    {
        hash = (uint16_t) (hash * 31u + (uint8_t) key[i]);
    }
    return (uint8_t) (hash & 0xFF);
}

static uint8_t validate_key_len(const char* key, uint8_t* out_len)
{
    size_t len;

    if (!key || !out_len)
    {
        return 0;
    }

    len = strlen(key);
    if (len == 0 || len >= NKV_MAX_KEY_LEN)
    {
        return 0;
    }

    *out_len = (uint8_t) len;
    return 1;
}

#if NKV_NS_ENABLE
static uint8_t validate_ns_len(const char* ns, uint8_t* out_len)
{
    size_t len;

    if (!ns || !out_len)
    {
        return 0;
    }

    len = strlen(ns);
    if (len == 0 || len >= NKV_NS_MAX_LEN)
    {
        return 0;
    }

    *out_len = (uint8_t) len;
    return 1;
}
#endif

/* ==================== 块头和数据分开存放 ==================== */

uint32_t nkv_record_size(uint8_t key_len, uint8_t val_len)
{
    return BLOCK_HEAD + DATA_SIZE(key_len, val_len);
}

static uint8_t header_check(const nkv_entry_t* e)
{
    return (uint8_t) calc_crc16((const uint8_t*) e, offsetof(nkv_entry_t, check));
}

static uint8_t valid_header(const nkv_entry_t* e)
{
#if NKV_MAX_VALUE_LEN < UINT8_MAX
    if (e->val_len > NKV_MAX_VALUE_LEN)
    {
        return 0;
    }
#endif
    return e->key_len && e->key_len < NKV_MAX_KEY_LEN && e->check == header_check(e);
}

static uint8_t all_bytes(const uint8_t* buf, uint32_t len, uint8_t byte)
{
    for (uint32_t i = 0; i < len; i++)
    {
        if (buf[i] != byte)
        {
            return 0;
        }
    }
    return 1;
}

static nkv_err_t integrity_error(void)
{
    g_nkv.integrity_errors++;
    return NKV_ERR_CRC;
}

/* 参考 Fls 的写后比较，分片回读，避免为待写数据再分配一条记录。 */
static nkv_err_t program(uint32_t addr, const uint8_t* data, uint32_t len)
{
    if (g_nkv.flash.write(addr, data, len) != 0)
    {
        return NKV_ERR_FLASH;
    }
#if NKV_VERIFY_ON_GC || NKV_VERIFY_ON_WRITE
    if (g_nkv.gc_active ? NKV_VERIFY_ON_GC : (NKV_VERIFY_ON_WRITE && g_nkv.initialized))
    {
        static uint8_t check[32];
        while (len)
        {
            uint32_t n = len < sizeof(check) ? len : sizeof(check);
            if (g_nkv.flash.read(addr, check, n) != 0)
            {
                return NKV_ERR_FLASH;
            }
            if (memcmp(data, check, n))
            {
                return integrity_error();
            }
            addr += n;
            data += n;
            len -= n;
        }
    }
#endif
    return NKV_OK;
}

static nkv_err_t write_header(uint32_t addr, nkv_entry_t* e)
{
    e->check = header_check(e);
    memset(g_buf, 0xff, META_SIZE);
    memcpy(g_buf, e, sizeof(*e));
    return program(addr, g_buf, META_SIZE);
}

static nkv_err_t write_flag(uint32_t addr)
{
    memset(g_buf, 0, g_nkv.flash.align);
    return program(addr, g_buf, g_nkv.flash.align);
}

/* 数据区紧凑保存 key + value + CRC16，校验后可直接用于搬迁。 */
static nkv_err_t load_data(uint32_t addr, const nkv_entry_t* e)
{
    uint16_t len = e->key_len + e->val_len;
    uint16_t stored;
    if (g_nkv.flash.read(addr, g_buf, len + NKV_CRC_SIZE) != 0)
    {
        return NKV_ERR_FLASH;
    }
    memcpy(&stored, g_buf + len, sizeof(stored));
    return stored == calc_crc16(g_buf, len) ? NKV_OK : integrity_error();
}

/* ==================== 缓存层 ==================== */
#if NKV_CACHE_ENABLE
/* 查找缓存中的键 */
static nkv_cache_entry_t* cache_find(const char* key)
{
    uint8_t klen;
    if (!validate_key_len(key, &klen))
    {
        return NULL;
    }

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
        {
            return i;
        }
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
    {
        return;
    }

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
    {
        return;
    }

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

/* ==================== 完整地址表 ==================== */

static nkv_entry_t slot_header(const nkv_index_t* item)
{
    return (nkv_entry_t) {item->data_offset, item->key_len, item->val_len, item->key_hash, 0};
}

static uint8_t key_matches(const uint8_t* key, uint8_t len, uint8_t hash)
{
    return !memchr(key, 0, len) && hash_key((const char*) key, len) == hash;
}

/* 读失败不等于数据损坏，只有实际 CRC 比对结果可以改变键状态。 */
static nkv_err_t load_indexed(nkv_index_t* item)
{
    nkv_entry_t e   = slot_header(item);
    nkv_err_t   err = load_data(ACTIVE_BASE + item->data_offset, &e);
    if (err != NKV_ERR_FLASH)
    {
        item->inconsistent = err == NKV_ERR_CRC;
#if NKV_CACHE_ENABLE
        if (item->inconsistent)
        {
            nkv_cache_clear();
        }
#endif
    }
    return err;
}

static nkv_err_t read_value(nkv_index_t* item, void* buf, uint8_t size, uint8_t* out_len)
{
    uint8_t len = item->val_len < size ? item->val_len : size;
    if (item->inconsistent)
    {
        return NKV_ERR_CRC;
    }
#if NKV_VERIFY_ON_READ
    nkv_err_t err = load_indexed(item);
    if (err != NKV_OK)
    {
        return err;
    }
    memcpy(buf, g_buf + item->key_len, len);
#else
    if (g_nkv.flash.read(ACTIVE_BASE + item->data_offset + item->key_len, buf, len) != 0)
    {
        return NKV_ERR_FLASH;
    }
#endif
    if (out_len)
    {
        *out_len = len;
    }
    return NKV_OK;
}

/* 动态键按哈希有序。未找到时 slot 是可插入的位置。 */
static nkv_err_t lookup(const char* key, uint16_t* slot)
{
    uint8_t len;
    if (!validate_key_len(key, &len))
    {
        return NKV_ERR_INVALID;
    }
    uint8_t  hash = hash_key(key, len);
    uint16_t lo = 0, hi = g_nkv.index_count;
    while (lo < hi)
    {
        uint16_t mid = lo + (hi - lo) / 2;
        if (g_nkv.index[mid].key_hash < hash)
        {
            lo = mid + 1;
        }
        else
        {
            hi = mid;
        }
    }
    for (; lo < g_nkv.index_count && g_nkv.index[lo].key_hash == hash; lo++)
    {
        const nkv_index_t* item = &g_nkv.index[lo];
        if (item->key_len != len)
        {
            continue;
        }
        uint8_t candidate[NKV_MAX_KEY_LEN];
        if (g_nkv.flash.read(ACTIVE_BASE + item->data_offset, candidate, len) != 0)
        {
            return NKV_ERR_FLASH;
        }
        if (!key_matches(candidate, len, hash))
        {
            return integrity_error();
        }
        if (!memcmp(key, candidate, len))
        {
            *slot = lo;
            return NKV_OK;
        }
    }
    *slot = lo;
    return NKV_ERR_NOT_FOUND;
}

#if NKV_IMMEDIATE_ENABLE
static uint8_t immediate_key(const char* key)
{
    for (uint8_t i = 0; i < g_nkv.immediate_count; i++)
    {
        if (!strcmp(key, g_nkv.immediate_keys[i]))
        {
            return 1;
        }
    }
    return 0;
}
#endif

/* 普通键不得占用已登记但尚未写入的紧急键槽位。 */
static uint8_t index_full(const char* key, uint16_t users)
{
    if (!strcmp(key, NKV_VER_KEY))
    {
        return 0;
    }
#if NKV_IMMEDIATE_ENABLE
    if (!immediate_key(key))
    {
        users += g_nkv.immediate_slots;
    }
#endif
    return users >= NKV_INDEX_SIZE;
}

/* 运行时和挂载时共用相同的提交规则。更新原槽，删除释放槽位。 */
static void publish(const char* key, uint16_t slot, uint8_t exists, const nkv_entry_t* e)
{
    nkv_index_t* at = &g_nkv.index[slot];
#if NKV_IMMEDIATE_ENABLE
    if (exists != (e->val_len != 0) && immediate_key(key))
    {
        if (exists)
        {
            g_nkv.immediate_slots++;
        }
        else
        {
            g_nkv.immediate_slots--;
        }
    }
#endif
    if (exists)
    {
        g_nkv.live_bytes -= ENTRY_SIZE(*at);
    }
    if (!strcmp(key, NKV_VER_KEY))
    {
        g_nkv.has_version = e->val_len != 0;
    }
    if (e->val_len)
    {
        if (!exists)
        {
            memmove(at + 1, at, (g_nkv.index_count - slot) * sizeof(*at));
            g_nkv.index_count++;
        }
        at->inconsistent = 0;
        at->header_no    = (uint16_t) ((g_nkv.write_offset - AREA_HEAD) / BLOCK_HEAD);
        at->data_offset  = e->data_offset;
        at->key_hash     = e->key_hash;
        at->key_len      = e->key_len;
        at->val_len      = e->val_len;
        g_nkv.live_bytes += ENTRY_SIZE(*e);
    }
    else if (exists)
    {
        g_nkv.index_count--;
        memmove(at, at + 1, (g_nkv.index_count - slot) * sizeof(*at));
    }
}

static void reset_index(void)
{
#if NKV_IMMEDIATE_ENABLE
    g_nkv.immediate_slots = g_nkv.immediate_count;
#endif
    g_nkv.index_count  = 0;
    g_nkv.has_version  = 0;
    g_nkv.live_bytes   = 0;
    g_nkv.write_offset = AREA_HEAD;
    g_nkv.data_offset  = g_nkv.area_size;
#if NKV_CACHE_ENABLE
    nkv_cache_clear();
#endif
}

static nkv_err_t check_blank(uint32_t addr, uint32_t len, uint8_t* blank)
{
    *blank = 0;
    while (len)
    {
        uint32_t n = len > sizeof(g_buf) ? sizeof(g_buf) : len;
        if (g_nkv.flash.read(addr, g_buf, n) != 0)
        {
            return NKV_ERR_FLASH;
        }
        if (!all_bytes(g_buf, n, 0xff))
        {
            return NKV_OK;
        }
        len -= n;
        addr += n;
    }
    *blank = 1;
    return NKV_OK;
}

static nkv_err_t mount_record(const nkv_entry_t* e)
{
    nkv_err_t err = load_data(ACTIVE_BASE + e->data_offset, e);
    if (err == NKV_ERR_FLASH || (err != NKV_OK && !e->val_len))
    {
        return err;
    }
    /* 不能确定键身份时不猜测归属，也不能让损坏的删除标记复活旧值。 */
    if (!key_matches(g_buf, e->key_len, e->key_hash))
    {
        return err == NKV_ERR_CRC ? err : integrity_error();
    }
    uint8_t bad       = err == NKV_ERR_CRC;
    g_buf[e->key_len] = 0;
    const char* key   = (const char*) g_buf;
    uint16_t    slot;
    err = lookup(key, &slot);
    if (err != NKV_OK && err != NKV_ERR_NOT_FOUND)
    {
        return err;
    }
    if (err == NKV_ERR_NOT_FOUND && e->val_len && USER_COUNT >= NKV_INDEX_SIZE && strcmp(key, NKV_VER_KEY))
    {
        return NKV_ERR_INDEX_FULL;
    }
    publish(key, slot, err == NKV_OK, e);
    if (e->val_len)
    {
        g_nkv.index[slot].inconsistent = bad;
    }
    return NKV_OK;
}

/* 一轮只处理一个块头及其关联记录，控制启动时单次任务的工作量。 */
static nkv_err_t scan_block(void)
{
    if (AVAILABLE < BLOCK_HEAD)
    {
        return integrity_error();
    }
    if (g_nkv.flash.read(ACTIVE_BASE + g_nkv.write_offset, g_buf, BLOCK_HEAD) != 0)
    {
        return NKV_ERR_FLASH;
    }
    if (!all_bytes(g_buf + META_SIZE, g_nkv.flash.align, 0))
    {
        if (!all_bytes(g_buf, BLOCK_HEAD, 0xff))
        {
            /* 半写记录不复用，下一次普通写先换区。 */
            g_nkv.data_offset = g_nkv.write_offset;
        }
        g_nkv.initialized = 1;
        g_job.phase       = JOB_IDLE;
        return NKV_OK;
    }
    nkv_entry_t e;
    memcpy(&e, g_buf, sizeof(e));
    if (!valid_header(&e) || ENTRY_SIZE(e) + BLOCK_HEAD > AVAILABLE ||
        e.data_offset != g_nkv.data_offset - DATA_SIZE(e.key_len, e.val_len))
    {
        return integrity_error();
    }
    if (all_bytes(g_buf + META_SIZE + g_nkv.flash.align, g_nkv.flash.align, 0xff))
    {
        nkv_err_t err = mount_record(&e);
        if (err != NKV_OK)
        {
            return err;
        }
    }
    g_nkv.data_offset = e.data_offset;
    g_nkv.write_offset += BLOCK_HEAD;
    return NKV_OK;
}

/* ==================== 双区挂载与提交 ==================== */

nkv_err_t nkv_internal_init(const nkv_flash_ops_t* ops)
{
    if (!ops || !ops->read || !ops->write || !ops->erase || ops->sector_count < 2 ||
        ops->sector_count > NKV_MAX_TRACKED_SECTORS || ops->sector_count % 2 || ops->align < 2 || ops->align > 32 ||
        (ops->align & (ops->align - 1u)) || !ops->sector_size || ops->sector_size % ops->align ||
        ops->base % ops->align || (uint64_t) ops->sector_size * ops->sector_count + ops->base > UINT32_MAX + 1ull)
    {
        return NKV_ERR_INVALID;
    }
    nkv_flash_ops_t flash = *ops;
    memset(&g_nkv, 0, sizeof(g_nkv));
    memset(&g_job, 0, sizeof(g_job));
    g_nkv.flash     = flash;
    g_nkv.area_size = flash.sector_size * AREA_SECTORS;
    /* 运行表中的 23 位数据偏移和 16 位块头编号必须覆盖整个区。 */
    if (g_nkv.area_size < AREA_HEAD + BLOCK_HEAD + 2u * MAX_RECORD + RESERVE + IMMEDIATE_SIZE ||
        g_nkv.area_size > 0x800000u || g_nkv.area_size / (BLOCK_HEAD + DATA_SIZE(1u, 0u)) > UINT16_MAX + 1u
#if NKV_IMMEDIATE_ENABLE
        || NKV_IMMEDIATE_MAX_VALUE > NKV_MAX_VALUE_LEN
#endif
    )
    {
        g_nkv.area_size = 0;
        return NKV_ERR_INVALID;
    }
    return NKV_OK;
}

static nkv_err_t erase_sector(uint8_t idx)
{
    if (g_nkv.flash.erase(SECTOR_ADDR(idx)) != 0)
    {
        return NKV_ERR_FLASH;
    }
    g_nkv.erase_count[idx]++;
    return NKV_OK;
}

static nkv_err_t prepare_area(uint8_t idx, uint32_t seq)
{
    nkv_area_hdr_t hdr = {AREA_MAGIC, seq, g_nkv.area_size, g_nkv.flash.align, g_nkv.flash.sector_count, 0};
    hdr.crc            = calc_crc16((const uint8_t*) &hdr, offsetof(nkv_area_hdr_t, crc));
    uint32_t len       = ALIGN(sizeof(hdr));
    memset(g_buf, 0xff, len);
    memcpy(g_buf, &hdr, sizeof(hdr));
    return program(SECTOR_ADDR(idx), g_buf, len);
}

/* 区头最后一个独立编程单元全为 0 才承认整区已提交。 */
static nkv_err_t commit_area(uint8_t idx)
{
    return write_flag(SECTOR_ADDR(idx) + AREA_HEAD - g_nkv.flash.align);
}

static nkv_err_t finish_empty(void)
{
    nkv_err_t err = commit_area(0);
    if (err == NKV_OK)
    {
        reset_index();
        g_nkv.gc_count      = 0;
        g_nkv.write_count   = 0;
        g_nkv.active_sector = 0;
        g_nkv.sector_seq    = 1;
        g_nkv.initialized   = 1;
    }
    return err;
}

nkv_err_t nkv_format(void)
{
    if (!g_nkv.area_size)
    {
        return NKV_ERR_INVALID;
    }
    if (nkv_is_busy())
    {
        return NKV_ERR_BUSY;
    }
    g_nkv.initialized = 0;
    for (uint8_t i = 0; i < g_nkv.flash.sector_count; i++)
    {
        uint8_t   blank;
        nkv_err_t err = check_blank(SECTOR_ADDR(i), g_nkv.flash.sector_size, &blank);
        if (err != NKV_OK || (!blank && erase_sector(i) != NKV_OK))
        {
            return NKV_ERR_FLASH;
        }
    }
    nkv_err_t err = prepare_area(0, 1);
    return err == NKV_OK ? finish_empty() : err;
}

/* 每轮只检查一个区头。用已提交区的代次选择活动区。 */
static nkv_err_t scan_area(void)
{
    uint8_t idx = (uint8_t) g_job.cursor;
    if (g_nkv.flash.read(SECTOR_ADDR(idx), g_buf, AREA_HEAD) != 0)
    {
        return NKV_ERR_FLASH;
    }
    nkv_area_hdr_t hdr;
    memcpy(&hdr, g_buf, sizeof(hdr));
    if (hdr.magic == AREA_MAGIC && hdr.area_size == g_nkv.area_size && hdr.align == g_nkv.flash.align &&
        hdr.sector_count == g_nkv.flash.sector_count && hdr.crc == calc_crc16(g_buf, offsetof(nkv_area_hdr_t, crc)) &&
        all_bytes(g_buf + AREA_HEAD - g_nkv.flash.align, g_nkv.flash.align, 0) &&
        (!g_job.found || (int32_t) (hdr.seq - g_nkv.sector_seq) > 0))
    {
        g_job.found         = 1;
        g_nkv.active_sector = idx;
        g_nkv.sector_seq    = hdr.seq;
    }
    g_job.cursor += AREA_SECTORS;
    if (g_job.cursor == g_nkv.flash.sector_count)
    {
        g_job.cursor = 0;
        g_job.phase  = g_job.found ? JOB_SCAN_BLOCK : JOB_SCAN_BLANK;
    }
    return NKV_OK;
}

/* 无有效区时逐段核实空白，不能因未知格式或故障而误擦数据。 */
static nkv_err_t scan_blank(void)
{
    uint32_t n = g_nkv.area_size * 2u - g_job.cursor;
    if (n > sizeof(g_buf))
    {
        n = sizeof(g_buf);
    }
    uint8_t   blank;
    nkv_err_t err = check_blank(g_nkv.flash.base + g_job.cursor, n, &blank);
    if (err != NKV_OK || !blank)
    {
        return err != NKV_OK ? err : NKV_ERR_INVALID;
    }
    g_job.cursor += n;
    if (g_job.cursor == g_nkv.area_size * 2u)
    {
        g_job.phase = JOB_INIT_PREPARE;
    }
    return NKV_OK;
}

static nkv_err_t begin_scan(void)
{
    if (nkv_is_busy())
    {
        return NKV_ERR_BUSY;
    }
    if (!g_nkv.area_size)
    {
        return NKV_ERR_INVALID;
    }
    g_job.result = NKV_OK;
    if (!g_nkv.initialized)
    {
        reset_index();
        g_job.cursor = 0;
        g_job.found  = 0;
        g_job.phase  = JOB_SCAN_AREA;
    }
    return NKV_OK;
}

uint8_t nkv_is_ready(void)
{
    return g_nkv.initialized;
}

#if NKV_ASYNC_ENABLE
nkv_err_t nkv_scan_async(void)
{
    nkv_err_t err = begin_scan();
    #if NKV_JOB_CALLBACK_ENABLE
    if (err == NKV_OK && nkv_is_busy())
    {
        g_job.notify = NKV_JOB_INIT;
    }
    #endif
    return err;
}
#endif

nkv_err_t nkv_scan(void)
{
    nkv_err_t err = begin_scan();
    return err == NKV_OK ? run_job() : err;
}

uint8_t nkv_is_sector_valid(uint8_t idx)
{
    return g_nkv.initialized && idx >= g_nkv.active_sector && idx < g_nkv.active_sector + AREA_SECTORS;
}

/* ==================== 双向写入与换区 ==================== */

static void start_gc(void)
{
    g_nkv.gc_active   = 1;
    g_job.dest        = g_nkv.active_sector ? 0 : AREA_SECTORS;
    g_job.erase_idx   = g_job.dest;
    g_job.dest_offset = g_nkv.area_size;
    g_job.cursor      = 0;
    g_job.phase       = JOB_ERASE;
}

/* 每次只提交一个驱动写操作。源索引直到整个目标区提交后才切换。 */
static nkv_err_t copy_step(void)
{
    uint32_t base = SECTOR_ADDR(g_job.dest);
    uint32_t hdr  = BLOCK_ADDR(base, g_job.cursor);
    if (g_job.cursor == g_nkv.index_count)
    {
        if (g_job.cursor * BLOCK_HEAD + g_nkv.area_size - g_job.dest_offset != g_nkv.live_bytes)
        {
            return integrity_error();
        }
        g_job.phase = JOB_SWITCH;
        return NKV_OK;
    }

    nkv_entry_t e   = slot_header(&g_nkv.index[g_job.cursor]);
    uint32_t    len = DATA_SIZE(e.key_len, e.val_len);
    if (g_job.phase == JOB_COPY)
    {
        if (AREA_HEAD + (g_job.cursor + 2u) * BLOCK_HEAD + len > g_job.dest_offset)
        {
            return NKV_ERR_NO_SPACE;
        }
        g_job.dest_offset -= len;
        e.data_offset = g_job.dest_offset;
        g_job.phase   = JOB_COPY_DATA;
        return write_header(hdr, &e);
    }
    if (g_job.phase == JOB_COPY_DATA)
    {
        nkv_err_t err = load_indexed(&g_nkv.index[g_job.cursor]);
#if NKV_ISOLATE_CORRUPT
        /* 只隔离还能识别键的值。原始数据连同错误 CRC 原样搬迁，绝不重算为有效值。 */
        if (err == NKV_ERR_CRC && key_matches(g_buf, e.key_len, e.key_hash))
        {
            err = NKV_OK;
        }
#endif
        if (err != NKV_OK)
        {
            return err;
        }
        uint32_t used = e.key_len + e.val_len + NKV_CRC_SIZE;
        memset(g_buf + used, 0xff, len - used);
        g_job.phase = JOB_COPY_VALID;
        return program(base + g_job.dest_offset, g_buf, len);
    }
    g_job.cursor++;
    g_job.phase = JOB_COPY;
    return write_flag(hdr + META_SIZE);
}

static nkv_err_t switch_area(void)
{
    nkv_err_t err = commit_area(g_job.dest);
    if (err != NKV_OK)
    {
        /* 编程回调报错也可能已经写完，重新挂载前禁止在旧区追加。 */
        g_nkv.initialized = 0;
        return err;
    }

    /* 搬迁按索引顺序进行，根据各块的对齐长度一次重定位，不需要第二张表。 */
    uint32_t data = g_nkv.area_size;
    for (uint16_t i = 0; i < g_nkv.index_count; i++)
    {
        nkv_index_t* item = &g_nkv.index[i];
        data -= DATA_SIZE(item->key_len, item->val_len);
        item->header_no   = i;
        item->data_offset = data;
    }
    g_nkv.active_sector = g_job.dest;
    g_nkv.sector_seq++;
    g_nkv.gc_count++;
    g_nkv.gc_active    = 0;
    g_nkv.write_offset = AREA_HEAD + g_nkv.index_count * BLOCK_HEAD;
    g_nkv.data_offset  = data;
    g_job.phase        = g_job.size ? JOB_LOOKUP : JOB_IDLE;
    return NKV_OK;
}

static nkv_err_t plan_write(void)
{
    nkv_err_t err = lookup(g_job.key, &g_job.slot);
    if (err != NKV_OK && err != NKV_ERR_NOT_FOUND)
    {
        return err;
    }
    nkv_entry_t* e    = &g_job.entry;
    uint32_t     next = g_nkv.live_bytes + (e->val_len ? g_job.size : 0u);
    g_job.old_header  = 0;
    if (err == NKV_OK)
    {
        nkv_index_t* old = &g_nkv.index[g_job.slot];
        g_job.old_header = BLOCK_ADDR(ACTIVE_BASE, old->header_no);
        next -= ENTRY_SIZE(*old);
#if NKV_SKIP_UNCHANGED
        if (e->val_len == old->val_len)
        {
            err = load_indexed(old);
            if (err == NKV_ERR_FLASH)
            {
                return err;
            }
            if (err == NKV_OK && memcmp(g_buf, g_job.record, e->key_len + e->val_len) == 0)
            {
                g_job.phase = JOB_IDLE;
                return NKV_OK;
            }
        }
#endif
    }
    else if (e->val_len && index_full(g_job.key, USER_COUNT))
    {
        return NKV_ERR_INDEX_FULL;
    }
    /* 头与数据之间始终保留一个全空块头。普通写还需保留紧急配额。 */
    uint32_t needed = g_job.size + BLOCK_HEAD;
#if NKV_IMMEDIATE_ENABLE
    if (g_job.immediate)
    {
        if (needed > AVAILABLE || next > NORMAL_LIMIT + IMMEDIATE_SIZE)
        {
            return NKV_ERR_NO_SPACE;
        }
    }
    else
#endif
    {
        if (next > NORMAL_LIMIT && next > g_nkv.live_bytes)
        {
            return NKV_ERR_NO_SPACE;
        }
        if (needed + RESERVE > AVAILABLE)
        {
            if (AREA_HEAD + g_nkv.live_bytes + needed + RESERVE > g_nkv.area_size)
            {
                return NKV_ERR_NO_SPACE;
            }
            start_gc();
            return NKV_OK;
        }
    }
    e->data_offset = g_nkv.data_offset - DATA_SIZE(e->key_len, e->val_len);
    g_job.phase    = JOB_WRITE;
    return NKV_OK;
}

static nkv_err_t commit_record(void)
{
    uint32_t  flag = ACTIVE_BASE + g_nkv.write_offset + META_SIZE;
    nkv_err_t err  = write_flag(flag);
    if (err != NKV_OK)
    {
        if (g_nkv.flash.read(flag, g_buf, g_nkv.flash.align) != 0)
        {
            g_nkv.initialized = 0;
            return NKV_ERR_COMMIT_UNKNOWN;
        }
        if (!all_bytes(g_buf, g_nkv.flash.align, 0))
        {
            g_nkv.data_offset = g_nkv.write_offset;
            return err;
        }
        /* 驱动报错，但独立的提交标记已完全落盘，重启也会选中新值。 */
        err = NKV_ERR_COMMITTED;
    }
    /* 必须先公布新地址，再尝试写旧块的失效标志。 */
    const nkv_entry_t* e = &g_job.entry;
    publish(g_job.key, g_job.slot, g_job.old_header != 0, e);
    g_nkv.data_offset = e->data_offset;
    g_nkv.write_offset += BLOCK_HEAD;
    g_nkv.write_count++;
#if NKV_CACHE_ENABLE
    if (e->val_len)
    {
        cache_update(g_job.key, g_job.record + e->key_len, e->val_len);
    }
    else
    {
        cache_remove(g_job.key);
    }
#endif
    g_job.phase = g_job.old_header && err == NKV_OK ? JOB_CLEAN : JOB_IDLE;
    return err;
}

static nkv_err_t step_job(void)
{
    switch (g_job.phase)
    {
        case JOB_SCAN_AREA:
            return scan_area();
        case JOB_SCAN_BLANK:
            return scan_blank();
        case JOB_SCAN_BLOCK:
            return scan_block();
        case JOB_INIT_PREPARE:
            g_job.phase = JOB_INIT_COMMIT;
            return prepare_area(0, 1);
        case JOB_INIT_COMMIT:
            g_job.phase = JOB_IDLE;
            return finish_empty();
        case JOB_LOOKUP:
            return plan_write();
        case JOB_ERASE:
            if (erase_sector(g_job.erase_idx++) != NKV_OK)
            {
                return NKV_ERR_FLASH;
            }
            if (g_job.erase_idx == g_job.dest + AREA_SECTORS)
            {
                g_job.phase = JOB_PREPARE;
            }
            return NKV_OK;
        case JOB_PREPARE:
            g_job.phase = JOB_COPY;
            return prepare_area(g_job.dest, g_nkv.sector_seq + 1u);
        case JOB_COPY:
        case JOB_COPY_DATA:
        case JOB_COPY_VALID:
            return copy_step();
        case JOB_SWITCH:
            return switch_area();
        case JOB_WRITE:
        case JOB_DATA: {
            uint8_t   header = g_job.phase == JOB_WRITE;
            nkv_err_t err = header
                                ? write_header(ACTIVE_BASE + g_nkv.write_offset, &g_job.entry)
                                : program(ACTIVE_BASE + g_job.entry.data_offset, g_job.record, g_job.size - BLOCK_HEAD);
            if (err != NKV_OK)
            {
                /* 不复用已编程或校验不通过的末端，旧索引仍然有效。 */
                g_nkv.data_offset = g_nkv.write_offset;
                return err;
            }
            g_job.phase = header ? JOB_DATA : JOB_COMMIT;
            return NKV_OK;
        }
        case JOB_COMMIT:
            return commit_record();
        case JOB_CLEAN:
            g_job.phase = JOB_IDLE;
            return write_flag(g_job.old_header + META_SIZE + g_nkv.flash.align) == NKV_OK ? NKV_OK : NKV_ERR_COMMITTED;
        default:
            return NKV_OK;
    }
}

uint8_t nkv_is_busy(void)
{
    return g_job.phase != JOB_IDLE;
}

nkv_err_t nkv_get_job_result(void)
{
    return nkv_is_busy() ? NKV_ERR_BUSY : g_job.result;
}

#if NKV_JOB_CALLBACK_ENABLE
void nkv_set_job_callback(nkv_job_callback_t callback)
{
    g_job_callback = callback;
}
#endif

void nkv_task(void)
{
    if (nkv_is_busy())
    {
        g_job.result = step_job();
        if (g_job.result != NKV_OK)
        {
            g_job.phase     = JOB_IDLE;
            g_nkv.gc_active = 0;
        }
#if NKV_JOB_CALLBACK_ENABLE
        /* 参考 Fee 的外部任务通知顺序，先释放任务槽，再通知一次最终结果。 */
        if (!nkv_is_busy() && g_job.notify)
        {
            nkv_job_type_t job = (nkv_job_type_t) g_job.notify;
            g_job.notify       = 0;
            if (g_job_callback)
            {
                g_job_callback(job, g_job.result);
            }
        }
#endif
    }
}

static nkv_err_t submit(const char* key, const void* value, uint8_t len)
{
    if (nkv_is_busy())
    {
        return NKV_ERR_BUSY;
    }
    uint8_t key_len;
    if (!g_nkv.initialized || !validate_key_len(key, &key_len) || (len && !value))
    {
        return NKV_ERR_INVALID;
    }
#if NKV_MAX_VALUE_LEN < UINT8_MAX
    if (len > NKV_MAX_VALUE_LEN)
    {
        return NKV_ERR_INVALID;
    }
#endif
    memcpy(g_job.key, key, key_len + 1u);
    g_job.entry = (nkv_entry_t) {0, key_len, len, hash_key(key, key_len), 0};
    g_job.size  = (uint16_t) ENTRY_SIZE(g_job.entry);
    memset(g_job.record, 0xff, g_job.size - BLOCK_HEAD);
    memcpy(g_job.record, key, key_len);
    if (len)
    {
        memcpy(g_job.record + key_len, value, len);
    }
    uint16_t crc = calc_crc16(g_job.record, key_len + len);
    memcpy(g_job.record + key_len + len, &crc, sizeof(crc));
#if NKV_IMMEDIATE_ENABLE
    g_job.immediate = 0;
#endif
    g_job.phase = JOB_LOOKUP;
    return NKV_OK;
}

static nkv_err_t run_job(void)
{
    while (nkv_is_busy())
    {
        nkv_task();
    }
    return g_job.result;
}

nkv_err_t nkv_set(const char* key, const void* value, uint8_t len)
{
    nkv_err_t err = submit(key, value, len);
    return err == NKV_OK ? run_job() : err;
}

nkv_err_t nkv_del(const char* key)
{
    return nkv_set(key, NULL, 0);
}

#if NKV_ASYNC_ENABLE
nkv_err_t nkv_set_async(const char* key, const void* value, uint8_t len)
{
    nkv_err_t err = submit(key, value, len);
    #if NKV_JOB_CALLBACK_ENABLE
    if (err == NKV_OK)
    {
        g_job.notify = len ? NKV_JOB_SET : NKV_JOB_DEL;
    }
    #endif
    return err;
}

nkv_err_t nkv_del_async(const char* key)
{
    return nkv_set_async(key, NULL, 0);
}
#endif

#if NKV_IMMEDIATE_ENABLE
nkv_err_t nkv_set_immediate_keys(const char* const* keys, uint8_t count)
{
    if (nkv_is_busy())
    {
        return NKV_ERR_BUSY;
    }
    if (!g_nkv.initialized || (count && !keys))
    {
        return NKV_ERR_INVALID;
    }
    uint8_t reserve = 0;
    for (uint8_t i = 0; i < count; i++)
    {
        uint16_t  slot;
        nkv_err_t err = lookup(keys[i], &slot);
        if (err != NKV_OK && err != NKV_ERR_NOT_FOUND)
        {
            return err;
        }
        if (!strcmp(keys[i], NKV_VER_KEY))
        {
            return NKV_ERR_INVALID;
        }
        for (uint8_t j = 0; j < i; j++)
        {
            if (!strcmp(keys[i], keys[j]))
            {
                return NKV_ERR_INVALID;
            }
        }
        reserve += err == NKV_ERR_NOT_FOUND;
    }
    if (USER_COUNT + reserve > NKV_INDEX_SIZE)
    {
        return NKV_ERR_INDEX_FULL;
    }
    /* 整表校验通过后再切换，失败不影响原有登记。 */
    g_nkv.immediate_keys  = keys;
    g_nkv.immediate_count = count;
    g_nkv.immediate_slots = reserve;
    return NKV_OK;
}

uint8_t nkv_immediate_ready(void)
{
    return g_nkv.initialized && !nkv_is_busy() && (g_nkv.immediate_count || USER_COUNT < NKV_INDEX_SIZE) &&
           AVAILABLE >= BLOCK_HEAD + IMMEDIATE_SIZE && g_nkv.live_bytes <= NORMAL_LIMIT;
}

nkv_err_t nkv_set_immediate(const char* key, const void* value, uint8_t len)
{
    if (nkv_is_busy())
    {
        return NKV_ERR_BUSY;
    }
    if (!g_nkv.initialized || !key || !value || !len || len > NKV_IMMEDIATE_MAX_VALUE)
    {
        return NKV_ERR_INVALID;
    }
    if (g_nkv.immediate_count && !immediate_key(key))
    {
        return NKV_ERR_INVALID;
    }
    if (AVAILABLE < BLOCK_HEAD + IMMEDIATE_SIZE)
    {
        return NKV_ERR_NO_SPACE;
    }
    nkv_err_t err = submit(key, value, len);
    if (err != NKV_OK)
    {
        return err;
    }
    g_job.immediate = 1;
    return run_job();
}
#endif

#if NKV_INCREMENTAL_GC
static nkv_err_t request_gc(void)
{
    if (nkv_is_busy())
    {
        return NKV_ERR_BUSY;
    }
    if (!g_nkv.initialized)
    {
        return NKV_ERR_INVALID;
    }
    if (g_nkv.area_size - AVAILABLE <= AREA_HEAD + g_nkv.live_bytes)
    {
        return NKV_GC_NOT_NEEDED;
    }
    g_job.size = 0;
    start_gc();
    return NKV_OK;
}

nkv_err_t nkv_gc_request(void)
{
    nkv_err_t err = request_gc();
    #if NKV_JOB_CALLBACK_ENABLE
    if (err == NKV_OK)
    {
        g_job.notify = NKV_JOB_GC;
    }
    #endif
    return err;
}

uint8_t nkv_gc_step(uint8_t steps)
{
    if (!g_nkv.initialized || !steps)
    {
        return g_nkv.gc_active;
    }
    if (!g_nkv.gc_active)
    {
        (void) request_gc();
    }
    while (steps-- && g_nkv.gc_active)
    {
        nkv_task();
    }
    return g_nkv.gc_active;
}

uint8_t nkv_gc_active(void)
{
    return g_nkv.gc_active;
}
#endif

nkv_err_t nkv_get(const char* key, void* buf, uint8_t size, uint8_t* out_len)
{
    if (!g_nkv.initialized || !key || !buf)
    {
        return NKV_ERR_INVALID;
    }

#if NKV_CACHE_ENABLE
    nkv_cache_entry_t* cached = cache_find(key);
    if (cached)
    {
        uint8_t len = (cached->val_len < size) ? cached->val_len : size;
        memcpy(buf, cached->value, len);
        if (out_len)
        {
            *out_len = len;
        }
        return NKV_OK;
    }
#endif

    uint16_t  slot;
    nkv_err_t err = lookup(key, &slot);
    if (err != NKV_OK)
    {
        return err;
    }
    nkv_index_t* item = &g_nkv.index[slot];
    err               = read_value(item, buf, size, out_len);
    if (err != NKV_OK)
    {
        return err;
    }

#if NKV_CACHE_ENABLE
    if (item->val_len <= size)
    {
        cache_update(key, buf, item->val_len);
    }
#endif

    return NKV_OK;
}

uint8_t nkv_exists(const char* key)
{
    uint16_t slot;
    return g_nkv.initialized && lookup(key, &slot) == NKV_OK;
}

nkv_err_t nkv_get_key_status(const char* key, nkv_key_status_t* status)
{
    if (!g_nkv.initialized || !status)
    {
        return NKV_ERR_INVALID;
    }
    uint16_t  slot;
    nkv_err_t err = lookup(key, &slot);
    if (err == NKV_ERR_NOT_FOUND)
    {
        *status = NKV_KEY_MISSING;
        return NKV_OK;
    }
    if (err != NKV_OK)
    {
        return err;
    }
    err = load_indexed(&g_nkv.index[slot]);
    if (err == NKV_ERR_FLASH)
    {
        return err;
    }
    *status = err == NKV_OK ? NKV_KEY_VALID : NKV_KEY_INCONSISTENT;
    return NKV_OK;
}

nkv_err_t nkv_foreach(nkv_foreach_fn cb, void* ctx)
{
    if (!g_nkv.initialized || !cb)
    {
        return NKV_ERR_INVALID;
    }
    for (uint16_t i = 0; i < g_nkv.index_count; i++)
    {
        nkv_entry_t e   = slot_header(&g_nkv.index[i]);
        nkv_err_t   err = load_indexed(&g_nkv.index[i]);
#if NKV_ISOLATE_CORRUPT
        if (err == NKV_ERR_CRC)
        {
            continue;
        }
#endif
        if (err != NKV_OK)
        {
            return err;
        }
        char key[NKV_MAX_KEY_LEN];
        memcpy(key, g_buf, e.key_len);
        key[e.key_len] = '\0';
        if (cb(key, g_buf + e.key_len, e.val_len, ctx))
        {
            break;
        }
    }
    return NKV_OK;
}

void nkv_get_usage(uint32_t* used, uint32_t* total)
{
    if (used)
    {
        *used = g_nkv.area_size - AVAILABLE;
    }
    if (total)
    {
        *total = g_nkv.area_size;
    }
}

void nkv_get_stats(nkv_stats_t* stats)
{
    if (!stats)
    {
        return;
    }
    memset(stats, 0, sizeof(*stats));
    stats->integrity_errors = g_nkv.integrity_errors;
    if (!g_nkv.initialized)
    {
        return;
    }
    nkv_get_usage(&stats->used_bytes, &stats->total_bytes);
    stats->active_sector   = g_nkv.active_sector;
    stats->sector_seq      = g_nkv.sector_seq;
    stats->gc_count        = g_nkv.gc_count;
    stats->write_count     = g_nkv.write_count;
    stats->valid_sectors   = AREA_SECTORS;
    stats->free_sectors    = AREA_SECTORS;
    stats->valid_entries   = g_nkv.index_count;
    stats->deleted_entries = (g_nkv.write_offset - AREA_HEAD) / BLOCK_HEAD - g_nkv.index_count;
    stats->live_bytes      = g_nkv.live_bytes;
    stats->live_limit      = NORMAL_LIMIT;
    stats->garbage_bytes   = stats->used_bytes - AREA_HEAD - stats->live_bytes;
    stats->free_bytes      = AVAILABLE;
    stats->writable_bytes  = AVAILABLE > BLOCK_HEAD ? AVAILABLE - BLOCK_HEAD : 0;
    stats->index_free      = NKV_INDEX_SIZE - USER_COUNT;
#if NKV_IMMEDIATE_ENABLE
    stats->index_reserved = g_nkv.immediate_slots;
    stats->reserved_bytes = stats->writable_bytes < RESERVE ? stats->writable_bytes : RESERVE;
    stats->writable_bytes -= stats->reserved_bytes;
#endif
    for (uint16_t i = 0; i < g_nkv.index_count; i++)
    {
        stats->inconsistent_entries += g_nkv.index[i].inconsistent;
    }
    if (g_nkv.gc_active)
    {
        stats->gc_done  = (uint16_t) g_job.cursor;
        stats->gc_total = g_nkv.index_count;
    }
}

#if NKV_CACHE_ENABLE
void nkv_cache_stats(nkv_cache_stats_t* stats)
{
    if (!stats)
    {
        return;
    }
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
    {
        return;
    }

    memset(stats, 0, sizeof(nkv_wear_stats_t));

    for (uint8_t i = 0; i < g_nkv.flash.sector_count; i++)
    {
        stats->erase_count[i] = g_nkv.erase_count[i];
        stats->total_erases += g_nkv.erase_count[i];
        if (g_nkv.erase_count[i] > stats->max_erase)
        {
            stats->max_erase = g_nkv.erase_count[i];
        }
        if (i == 0 || g_nkv.erase_count[i] < stats->min_erase)
        {
            stats->min_erase = g_nkv.erase_count[i];
        }
    }
}

/* ==================== 默认值同步 ==================== */

static void nkv_sync_version(void)
{
    if (!g_nkv.initialized)
    {
        return;
    }

    uint32_t  saved_ver = 0;
    nkv_err_t err       = nkv_get(NKV_VER_KEY, &saved_ver, sizeof(saved_ver), NULL);

    if (err != NKV_OK && err != NKV_ERR_NOT_FOUND)
    {
        return;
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
                return;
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
                uint16_t  slot;
                nkv_err_t found = lookup(def->key, &slot);
                if (found == NKV_ERR_NOT_FOUND)
                {
                    found = nkv_set(def->key, def->value, def->len);
                }
                if (found != NKV_OK)
                {
                    return;
                }
            }
        }

        uint32_t new_ver = NKV_SETTING_VER;
        nkv_set(NKV_VER_KEY, &new_ver, sizeof(new_ver));
    }
}

/* ==================== 默认值API ==================== */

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
    {
        return NULL;
    }
    uint8_t klen;
    if (!validate_key_len(key, &klen))
    {
        return NULL;
    }

    for (uint16_t i = 0; i < g_nkv.default_count; i++)
    {
        const nkv_default_t* d = &g_nkv.defaults[i];
        uint8_t              def_len;
        if (d->key && validate_key_len(d->key, &def_len) && def_len == klen && memcmp(d->key, key, klen) == 0)
        {
            return d;
        }
    }
    return NULL;
}

nkv_err_t nkv_get_default(const char* key, void* buf, uint8_t size, uint8_t* out_len)
{
    if (!key || !buf)
    {
        return NKV_ERR_INVALID;
    }

    nkv_err_t err = nkv_get(key, buf, size, out_len);
    if (err != NKV_ERR_NOT_FOUND)
    {
        return err;
    }

    const nkv_default_t* def = nkv_find_default(key);
    if (def)
    {
        uint8_t len = (def->len < size) ? def->len : size;
        memcpy(buf, def->value, len);
        if (out_len)
        {
            *out_len = len;
        }
        return NKV_OK;
    }
    return NKV_ERR_NOT_FOUND;
}

nkv_err_t nkv_reset_key(const char* key)
{
    if (!key)
    {
        return NKV_ERR_INVALID;
    }
    const nkv_default_t* def = nkv_find_default(key);
    if (!def)
    {
        return NKV_ERR_NOT_FOUND;
    }
    return nkv_set(key, def->value, def->len);
}

nkv_err_t nkv_reset_all(void)
{
    if (!g_nkv.defaults)
    {
        return NKV_ERR_INVALID;
    }

    for (uint16_t i = 0; i < g_nkv.default_count; i++)
    {
        const nkv_default_t* d = &g_nkv.defaults[i];
        if (d->key && d->value && d->len > 0)
        {
            nkv_err_t err = nkv_set(d->key, d->value, d->len);
            if (err != NKV_OK)
            {
                return err;
            }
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
    {
        return NKV_ERR_INVALID;
    }

    if (nkv_is_busy())
    {
        return NKV_ERR_BUSY;
    }

    /* 提交第一项之前检查每一步的有效数据量。批中重复键以最近一项为准。 */
    uint32_t live  = g_nkv.live_bytes;
    uint16_t users = USER_COUNT;
    for (uint8_t i = 0; i < count; i++)
    {
        const nkv_batch_item_t* item = &items[i];
        uint8_t                 key_len;
#if NKV_MAX_VALUE_LEN < UINT8_MAX
        if (item->len > NKV_MAX_VALUE_LEN)
        {
            return NKV_ERR_INVALID;
        }
#endif
        if ((item->len && !item->value) || !validate_key_len(item->key, &key_len))
        {
            return NKV_ERR_INVALID;
        }
        uint8_t j = i;
        while (j && strcmp(item->key, items[j - 1].key))
        {
            j--;
        }
        uint8_t old_len;
        if (j)
        {
            old_len = items[j - 1].len;
        }
        else
        {
            uint16_t  slot;
            nkv_err_t err = lookup(item->key, &slot);
            if (err != NKV_OK && err != NKV_ERR_NOT_FOUND)
            {
                return err;
            }
            old_len = err == NKV_OK ? g_nkv.index[slot].val_len : 0;
        }
        /* 已登记的紧急键在删除后仍保留名额，整个批次中的普通键预算不变。 */
        if (strcmp(item->key, NKV_VER_KEY)
#if NKV_IMMEDIATE_ENABLE
            && !immediate_key(item->key)
#endif
        )
        {
            if (item->len && !old_len && index_full(item->key, users))
            {
                return NKV_ERR_INDEX_FULL;
            }
            users = users - (old_len != 0) + (item->len != 0);
        }
        uint32_t after = live - (old_len ? nkv_record_size(key_len, old_len) : 0u) +
                         (item->len ? nkv_record_size(key_len, item->len) : 0u);
        if (after > NORMAL_LIMIT && after > live)
        {
            return NKV_ERR_NO_SPACE;
        }
        live = after;
    }

    /* 参数全部通过后按顺序提交，重复键也遵循单键的更新规则。 */
    for (uint8_t i = 0; i < count; i++)
    {
        nkv_err_t err = nkv_set(items[i].key, items[i].value, items[i].len);
        if (err != NKV_OK)
        {
            return err;
        }
    }
    return NKV_OK;
}

nkv_err_t nkv_get_multi(const char** keys, uint8_t key_count, nkv_batch_item_t* out_items, uint8_t* out_count)
{
    if (!g_nkv.initialized || !keys || key_count == 0 || !out_items || !out_count)
    {
        return NKV_ERR_INVALID;
    }

    *out_count            = 0;
    uint8_t success_count = 0;

    for (uint8_t i = 0; i < key_count; i++)
    {
        if (!keys[i])
        {
            continue;
        }

        uint16_t  slot;
        nkv_err_t err = lookup(keys[i], &slot);
        if (err == NKV_ERR_INVALID || err == NKV_ERR_NOT_FOUND)
        {
            continue;
        }
        if (err != NKV_OK)
        {
            return err;
        }
        nkv_index_t* item = &g_nkv.index[slot];
        if (!out_items[success_count].value || out_items[success_count].len < item->val_len)
        {
            continue;
        }
        err = read_value(item, (void*) out_items[success_count].value, out_items[success_count].len, NULL);
        if (err != NKV_OK)
        {
            return err;
        }

        /* 填充输出结构 */
        out_items[success_count].key = keys[i];
        out_items[success_count].len = item->val_len;
        success_count++;

        if (success_count >= key_count)
        {
            break;
        }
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
    {
        return 0;
    }
    if (key_len >= NKV_MAX_KEY_LEN - ns_len - 1)
    {
        return 0;
    }
    if (ns_len + 1 + key_len + 1 > out_size)
    {
        return 0;
    }

    memcpy(out, ns, ns_len);
    out[ns_len] = NKV_NS_SEPARATOR;
    memcpy(out + ns_len + 1, key, key_len);
    out[ns_len + 1 + key_len] = '\0';
    return ns_len + 1 + key_len;
}

nkv_err_t nkv_set_ns(const char* ns, const char* key, const void* value, uint8_t len)
{
    if (!ns || !key)
    {
        return NKV_ERR_INVALID;
    }

    char full_key[NKV_MAX_KEY_LEN];
    if (!build_ns_key(ns, key, full_key, sizeof(full_key)))
    {
        return NKV_ERR_INVALID;
    }

    return nkv_set(full_key, value, len);
}

nkv_err_t nkv_get_ns(const char* ns, const char* key, void* buf, uint8_t size, uint8_t* out_len)
{
    if (!ns || !key || !buf)
    {
        return NKV_ERR_INVALID;
    }

    char full_key[NKV_MAX_KEY_LEN];
    if (!build_ns_key(ns, key, full_key, sizeof(full_key)))
    {
        return NKV_ERR_INVALID;
    }

    return nkv_get(full_key, buf, size, out_len);
}

nkv_err_t nkv_del_ns(const char* ns, const char* key)
{
    if (!ns || !key)
    {
        return NKV_ERR_INVALID;
    }

    char full_key[NKV_MAX_KEY_LEN];
    if (!build_ns_key(ns, key, full_key, sizeof(full_key)))
    {
        return NKV_ERR_INVALID;
    }

    return nkv_del(full_key);
}

/* 命名空间删除上下文 */
typedef struct
{
    char    keys[NKV_NS_DELETE_BATCH][NKV_MAX_KEY_LEN];
    uint8_t count;
} ns_del_ctx_t;

/* 收集命名空间 key 的回调 */
static uint8_t ns_collect_keys_cb(const char* key, const void* value, uint8_t val_len, void* ctx)
{
    (void) value;
    (void) val_len;
    ns_del_ctx_t* del_ctx = (ns_del_ctx_t*) ctx;

    memcpy(del_ctx->keys[del_ctx->count], key, strlen(key) + 1);
    del_ctx->count++;
    return del_ctx->count == NKV_NS_DELETE_BATCH;
}

nkv_err_t nkv_del_ns_all(const char* ns)
{
    /* 每轮只保留一小批键名。删除可能换区，必须从当前索引重新开始。 */
    ns_del_ctx_t batch;
    nkv_err_t    result = NKV_ERR_NOT_FOUND;
    do
    {
        batch.count   = 0;
        nkv_err_t err = nkv_foreach_ns(ns, ns_collect_keys_cb, &batch);
        if (err != NKV_OK)
        {
            return err;
        }
        for (uint8_t i = 0; i < batch.count; i++)
        {
            err = nkv_del_ns(ns, batch.keys[i]);
            if (err != NKV_OK)
            {
                return err;
            }
            result = NKV_OK;
        }
    }
    while (batch.count == NKV_NS_DELETE_BATCH);
    return result;
}

uint8_t nkv_exists_ns(const char* ns, const char* key)
{
    if (!ns || !key)
    {
        return 0;
    }

    char full_key[NKV_MAX_KEY_LEN];
    if (!build_ns_key(ns, key, full_key, sizeof(full_key)))
    {
        return 0;
    }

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
    {
        return 0;
    }
    if (key_len <= ns_ctx->ns_len + 1)
    {
        return 0; /* 继续遍历 */
    }
    if (memcmp(key, ns_ctx->ns, ns_ctx->ns_len) != 0 || key[ns_ctx->ns_len] != NKV_NS_SEPARATOR)
    {
        return 0; /* 继续遍历 */
    }

    /* 提取短 key（去掉命名空间前缀） */
    const char* short_key = key + ns_ctx->ns_len + 1;

    /* 调用用户回调 */
    return ns_ctx->user_cb(short_key, value, val_len, ns_ctx->user_ctx);
}

nkv_err_t nkv_foreach_ns(const char* ns, nkv_ns_foreach_fn cb, void* ctx)
{
    if (!g_nkv.initialized || !ns || !cb)
    {
        return NKV_ERR_INVALID;
    }

    uint8_t ns_len;
    if (!validate_ns_len(ns, &ns_len))
    {
        return NKV_ERR_INVALID;
    }

    ns_foreach_ctx_t ns_ctx = {.ns = ns, .ns_len = ns_len, .user_cb = cb, .user_ctx = ctx};

    return nkv_foreach(ns_foreach_filter, &ns_ctx);
}
#endif
