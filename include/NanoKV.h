/**
 * @file NanoKV.h
 * @brief NanoKV - 轻量级嵌入式KV存储库
 * @version 4.0
 * @date 2026-03-15
 *
 * @details 特性介绍：
 * - 追加写入：无需擦除即可更新，减少Flash磨损
 * - 多扇区环形：自动磨损均衡，充分利用存储空间
 * - 掉电安全：状态机 + CRC校验保障数据完整性
 * - LFU缓存：加速热点数据访问，提升读取性能
 * - 增量GC：分摊垃圾回收开销，适合实时系统
 * - 默认值支持：配置项可回退到预设值
 */

#ifndef __NANOKV_H
#define __NANOKV_H

#include "NanoKV_cfg.h"

#include <stdint.h>
#include <string.h>

/* ==================== 跨平台定义 ==================== */
#ifndef NKV_PACKED
    #if defined(__GNUC__) || defined(__clang__)
        #define NKV_PACKED __attribute__((packed))
    #else
        #define NKV_PACKED
    #endif
#endif

/* ==================== 常量定义 ==================== */
#define NKV_MAGIC               0x4B56 /* 扇区魔数 "KV" */
#define NKV_STATE_ERASED        0xFFFF /* 已擦除状态 (1111 1111 1111 1111) */
#define NKV_STATE_WRITING       0xFFFE /* 写入中状态 (1111 1111 1111 1110) */
#define NKV_STATE_VALID         0xFFFC /* 有效状态   (1111 1111 1111 1100) */
#define NKV_STATE_PRE_DEL       0xFFF8 /* 预删除状态 (1111 1111 1111 1000) */
#define NKV_STATE_DELETED       0x0000 /* 已删除状态 (0000 0000 0000 0000) */
#define NKV_HEADER_SIZE         6      /* 条目头大小 (state + key_len + val_len + key_hash + reserved) */
#define NKV_CRC_SIZE            2      /* CRC校验大小 */
#define NKV_SECTOR_HDR_SIZE     4      /* 扇区头大小 */
#define NKV_MAX_TRACKED_SECTORS 16     /* 最大跟踪扇区数（磨损均衡统计） */
#define NKV_FOREACH_MAX_KEYS    64     /* foreach 最大处理键数 */

/* ==================== 错误码 ==================== */
typedef enum
{
    NKV_OK = 0,        /* 成功 */
    NKV_ERR_NOT_FOUND, /* 未找到 */
    NKV_ERR_NO_SPACE,  /* 空间不足 */
    NKV_ERR_INVALID,   /* 参数无效 */
    NKV_ERR_FLASH,     /* Flash操作失败 */
    NKV_ERR_CRC,       /* CRC校验失败 */
} nkv_err_t;

/* ==================== 基础结构体 ==================== */

/* 扇区头 */
typedef struct
{
    uint16_t magic; /* 魔数 */
    uint16_t seq;   /* 序号 */
} NKV_PACKED nkv_sector_hdr_t;

/* KV条目头 */
typedef struct
{
    uint16_t state;    /* 状态 */
    uint8_t  key_len;  /* 键长度 */
    uint8_t  val_len;  /* 值长度 */
    uint8_t  key_hash; /* 键哈希（加速查找） */
    uint8_t  reserved; /* 保留字段（对齐） */
} NKV_PACKED nkv_entry_t;

/* 默认值条目 */
typedef struct
{
    const char* key;
    const void* value;
    uint8_t     len;
} nkv_default_t;

/* 版本迁移回调：old_ver -> new_ver，用户在回调中处理数据转换 */
typedef nkv_err_t (*nkv_migrate_fn)(uint32_t old_ver, uint32_t new_ver);

/* Flash操作回调 */
typedef int (*nkv_read_fn)(uint32_t addr, uint8_t* buf, uint32_t len);
typedef int (*nkv_write_fn)(uint32_t addr, const uint8_t* buf, uint32_t len);
typedef int (*nkv_erase_fn)(uint32_t addr);

/* Flash操作配置 */
typedef struct
{
    nkv_read_fn  read;
    nkv_write_fn write;
    nkv_erase_fn erase;
    uint32_t     base;         /* Flash基地址 */
    uint32_t     sector_size;  /* 扇区大小 */
    uint8_t      sector_count; /* 扇区数量 */
    uint8_t      align;        /* 对齐字节数 */
} nkv_flash_ops_t;

/* ==================== 缓存结构 ==================== */
#if NKV_CACHE_ENABLE
typedef struct
{
    char     key[NKV_MAX_KEY_LEN];
    uint8_t  value[NKV_MAX_VALUE_LEN];
    uint8_t  key_len;
    uint8_t  val_len;
    uint8_t  valid;
    uint32_t access_count;
} nkv_cache_entry_t;

typedef struct
{
    uint32_t hit_count;
    uint32_t miss_count;
    float    hit_rate;
} nkv_cache_stats_t;

typedef struct
{
    nkv_cache_entry_t entries[NKV_CACHE_SIZE];
    uint32_t          hit_count;
    uint32_t          miss_count;
} nkv_cache_t;
#endif

/* ==================== 磨损均衡统计结构 ==================== */
typedef struct
{
    uint32_t erase_count[NKV_MAX_TRACKED_SECTORS]; /* 各扇区擦除次数 */
    uint32_t total_erases;                         /* 总擦除次数 */
    uint32_t max_erase;                            /* 最大擦除次数 */
    uint32_t min_erase;                            /* 最小擦除次数 */
} nkv_wear_stats_t;

/* ==================== 主实例结构 ==================== */
typedef struct
{
    nkv_flash_ops_t flash;
    uint8_t         initialized;
    uint8_t         active_sector;
    uint16_t        sector_seq;
    uint32_t        write_offset;
    uint32_t        erase_count[NKV_MAX_TRACKED_SECTORS]; /* 各扇区擦除次数 */
    uint32_t        gc_count;                             /* GC执行总次数 */
    uint32_t        write_count;                          /* 总写入次数 */
#if NKV_INCREMENTAL_GC
    uint8_t  gc_src_sector;
    uint32_t gc_src_offset;
    uint8_t  gc_active;
    uint8_t  gc_bitmap[32];
#endif
    const nkv_default_t* defaults;
    uint16_t             default_count;
    nkv_migrate_fn       migrate_cb; /* 版本迁移回调 */
#if NKV_CACHE_ENABLE
    nkv_cache_t cache;
#endif
} nkv_instance_t;

/* ==================== 统计信息结构 ==================== */
typedef struct
{
    uint32_t used_bytes;      /* 活动扇区已用字节 */
    uint32_t total_bytes;     /* 总存储字节 */
    uint8_t  active_sector;   /* 当前活动扇区 */
    uint16_t sector_seq;      /* 当前扇区序号 */
    uint8_t  valid_sectors;   /* 有效扇区数 */
    uint8_t  free_sectors;    /* 空闲扇区数 */
    uint32_t valid_entries;   /* 有效KV条目数（需扫描） */
    uint32_t deleted_entries; /* 已删除条目数（需扫描） */
    uint32_t gc_count;        /* GC执行总次数 */
    uint32_t write_count;     /* 总写入次数 */
} nkv_stats_t;

/* ==================== KV API ==================== */

/* 初始化相关（由port层调用） */
nkv_err_t nkv_internal_init(const nkv_flash_ops_t* ops); /* 内部初始化 */
nkv_err_t nkv_scan(void);                                /* 扫描并恢复状态 */
nkv_err_t nkv_format(void);                              /* 格式化存储区 */

/* 遍历回调：返回 0 继续，非 0 停止 */
typedef uint8_t (*nkv_foreach_fn)(const char* key, const void* value, uint8_t val_len, void* ctx);

/* 基础操作 */
nkv_err_t nkv_set(const char* key, const void* value, uint8_t len);            /* 设置键值 */
nkv_err_t nkv_get(const char* key, void* buf, uint8_t size, uint8_t* out_len); /* 获取键值 */
nkv_err_t nkv_del(const char* key);                                            /* 删除键 */
uint8_t   nkv_exists(const char* key);                                         /* 检查键是否存在 */
void      nkv_get_usage(uint32_t* used, uint32_t* total);                      /* 获取使用情况 */
void      nkv_get_stats(nkv_stats_t* stats);                                   /* 获取详细统计信息 */
nkv_err_t nkv_foreach(nkv_foreach_fn cb, void* ctx);                           /* 遍历所有键值对 */

/* 默认值支持 */
void                 nkv_set_migrate_cb(nkv_migrate_fn cb);
void                 nkv_set_defaults(const nkv_default_t* defs, uint16_t count);
nkv_err_t            nkv_get_default(const char* key, void* buf, uint8_t size, uint8_t* out_len);
const nkv_default_t* nkv_find_default(const char* key);
nkv_err_t            nkv_reset_key(const char* key);
nkv_err_t            nkv_reset_all(void);

/* 内部函数导出 */
nkv_instance_t* nkv_get_instance(void);
uint8_t         nkv_is_sector_valid(uint8_t idx);

/* Record 编解码层接口 */
uint32_t  nkv_record_encode(uint8_t* buf, const char* key, uint8_t key_len, const void* val, uint8_t val_len);
nkv_err_t nkv_record_read_value(uint32_t addr, const nkv_entry_t* entry, void* buf, uint8_t size, uint8_t* out_len);

/* ==================== 增量GC API ==================== */
#if NKV_INCREMENTAL_GC
uint8_t nkv_gc_step(uint8_t steps); /* 手动执行GC步骤 */
uint8_t nkv_gc_active(void);        /* 获取GC状态 */
#endif

/* ==================== 缓存API ==================== */
#if NKV_CACHE_ENABLE
void nkv_cache_stats(nkv_cache_stats_t* stats);
void nkv_cache_clear(void);
#endif

/* ==================== 磨损均衡统计API ==================== */
void nkv_get_wear_stats(nkv_wear_stats_t* stats);

/* ==================== 默认值辅助宏 ==================== */
#define NKV_DEFAULT_SIZE(t)   (sizeof(t) / sizeof((t)[0]))
#define NKV_DEF_STR(k, v)     {.key = (k), .value = (v), .len = sizeof(v) - 1}
#define NKV_DEF_INT(k, v)     {.key = (k), .value = &(uint32_t) {v}, .len = sizeof(uint32_t)}
#define NKV_DEF_DATA(k, v, l) {.key = (k), .value = (v), .len = (l)}

/* ==================== 类型化便捷接口 ==================== */
static inline nkv_err_t nkv_set_i32(const char* key, int32_t val)
{
    return nkv_set(key, &val, sizeof(val));
}

static inline nkv_err_t nkv_get_i32(const char* key, int32_t* out)
{
    return nkv_get(key, out, sizeof(*out), NULL);
}

static inline nkv_err_t nkv_set_u32(const char* key, uint32_t val)
{
    return nkv_set(key, &val, sizeof(val));
}

static inline nkv_err_t nkv_get_u32(const char* key, uint32_t* out)
{
    return nkv_get(key, out, sizeof(*out), NULL);
}

static inline nkv_err_t nkv_set_u16(const char* key, uint16_t val)
{
    return nkv_set(key, &val, sizeof(val));
}

static inline nkv_err_t nkv_get_u16(const char* key, uint16_t* out)
{
    return nkv_get(key, out, sizeof(*out), NULL);
}

static inline nkv_err_t nkv_set_u8(const char* key, uint8_t val)
{
    return nkv_set(key, &val, sizeof(val));
}

static inline nkv_err_t nkv_get_u8(const char* key, uint8_t* out)
{
    return nkv_get(key, out, sizeof(*out), NULL);
}

static inline nkv_err_t nkv_set_str(const char* key, const char* str)
{
    size_t len;
    if (!str)
        return NKV_ERR_INVALID;
    len = strlen(str);
    if (len > NKV_MAX_VALUE_LEN)
        return NKV_ERR_INVALID;
    return nkv_set(key, str, (uint8_t) len);
}

static inline nkv_err_t nkv_get_str(const char* key, char* buf, uint8_t size, uint8_t* out_len)
{
    return nkv_get(key, buf, size, out_len);
}

/* ==================== 批量操作结构 ==================== */
typedef struct
{
    const char* key;
    const void* value;
    uint8_t     len;
} nkv_batch_item_t;

/* 批量操作 */
nkv_err_t nkv_set_multi(const nkv_batch_item_t* items, uint8_t count);
nkv_err_t nkv_get_multi(const char** keys, uint8_t key_count, nkv_batch_item_t* out_items, uint8_t* out_count);

#if NKV_NS_ENABLE
/* 命名空间操作 */
nkv_err_t nkv_set_ns(const char* ns, const char* key, const void* value, uint8_t len);
nkv_err_t nkv_get_ns(const char* ns, const char* key, void* buf, uint8_t size, uint8_t* out_len);
nkv_err_t nkv_del_ns(const char* ns, const char* key);
nkv_err_t nkv_del_ns_all(const char* ns);
uint8_t   nkv_exists_ns(const char* ns, const char* key);

/* 遍历指定命名空间 */
typedef uint8_t (*nkv_ns_foreach_fn)(const char* key, const void* value, uint8_t val_len, void* ctx);
nkv_err_t nkv_foreach_ns(const char* ns, nkv_ns_foreach_fn cb, void* ctx);
#endif

#endif /* __NANOKV_H */
