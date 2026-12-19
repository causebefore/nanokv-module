/**
 * @file NanoKV.h
 * @brief NanoKV - 轻量级嵌入式KV存储库
 * @version 1.0
 * @details 使用 v5 介质格式，双区轮换，地址索引，分步回收。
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
#define NKV_HEADER_SIZE         8u          /* 块元数据，后接独立的提交和失效单元 */
#define NKV_CRC_SIZE            2           /* CRC校验大小 */
#define NKV_MAX_TRACKED_SECTORS 16          /* 最大跟踪扇区数（磨损均衡统计） */
#define NKV_AREA_MAGIC          0x35564B4Eu /* NKV5，供共享介质的分区检查使用 */
#define NKV_AREA_HDR_SIZE       32u         /* v5 区头最小长度，32 字节编程粒度时占 64 字节 */

/* ==================== 错误码 ==================== */
typedef enum
{
    NKV_OK = 0,             /* 成功 */
    NKV_ERR_NOT_FOUND,      /* 未找到 */
    NKV_ERR_NO_SPACE,       /* 空间不足 */
    NKV_ERR_INVALID,        /* 参数无效 */
    NKV_ERR_FLASH,          /* Flash操作失败 */
    NKV_ERR_CRC,            /* CRC校验失败 */
    NKV_ERR_BUSY,           /* 有写入或回收任务未完成 */
    NKV_ERR_INDEX_FULL,     /* 用户地址表已满 */
    NKV_ERR_COMMITTED,      /* 本条已生效，但提交确认时遇到异常或旧块清理失败。不要盲目重试 */
    NKV_ERR_COMMIT_UNKNOWN, /* 本条提交结果无法确认，必须重新挂载并查询 */
    NKV_GC_NOT_NEEDED,      /* 无可回收空间，未受理 GC 任务 */
} nkv_err_t;

#if NKV_JOB_CALLBACK_ENABLE
typedef enum
{
    NKV_JOB_INIT = 1,
    NKV_JOB_SET,
    NKV_JOB_DEL,
    NKV_JOB_GC
} nkv_job_type_t;

typedef void (*nkv_job_callback_t)(nkv_job_type_t job, nkv_err_t result);
#endif

/* 区分缺失、可读和已隔离的值。驱动故障由接口直接返回。 */
typedef enum
{
    NKV_KEY_MISSING,
    NKV_KEY_VALID,
    NKV_KEY_INCONSISTENT
} nkv_key_status_t;

/* ==================== 基础结构体 ==================== */

/* KV条目头 */
typedef struct
{
    uint32_t data_offset; /* 键值数据相对于区首的偏移 */
    uint8_t  key_len;
    uint8_t  val_len;
    uint8_t  key_hash;
    uint8_t  check; /* 块头校验 */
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
    /* 位域只用于 RAM，介质格式不依赖编译器的位域布局。 */
    uint32_t data_offset  : 23;
    uint32_t inconsistent : 1;
    uint32_t key_len      : 8;
    uint16_t header_no;
    uint8_t  key_hash;
    uint8_t  val_len;
} nkv_index_t;

typedef struct
{
    nkv_flash_ops_t      flash;
    uint8_t              initialized;
    uint8_t              active_sector;
    uint32_t             sector_seq;
    uint32_t             area_size;                            /* 单个区的大小，含区头 */
    uint32_t             live_bytes;                           /* 最新有效记录占用，含对齐 */
    uint32_t             write_offset;                         /* 下一个块头的偏移，向高地址增长 */
    uint32_t             data_offset;                          /* 剩余数据空间上界，向低地址增长 */
    uint32_t             erase_count[NKV_MAX_TRACKED_SECTORS]; /* 各扇区擦除次数 */
    uint32_t             gc_count;                             /* GC执行总次数 */
    uint32_t             write_count;                          /* 总写入次数 */
    uint32_t             integrity_errors;                     /* 本次初始化以来检测到的校验错误次数 */
    uint8_t              gc_active;
    uint8_t              has_version;
    uint16_t             index_count;
    nkv_index_t          index[NKV_INDEX_SIZE + 1];
    const nkv_default_t* defaults;
    uint16_t             default_count;
    nkv_migrate_fn       migrate_cb; /* 版本迁移回调 */
#if NKV_IMMEDIATE_ENABLE
    const char* const* immediate_keys;
    uint8_t            immediate_count;
    uint8_t            immediate_slots; /* 已指定、尚未写入的键所需的索引槽 */
#endif
#if NKV_CACHE_ENABLE
    nkv_cache_t cache;
#endif
} nkv_instance_t;

/* ==================== 统计信息结构 ==================== */
typedef struct
{
    uint32_t used_bytes;      /* 活动区已用字节，含区头 */
    uint32_t total_bytes;     /* 活动区大小，含区头 */
    uint8_t  active_sector;   /* 当前活动扇区 */
    uint32_t sector_seq;      /* 当前扇区序号 */
    uint8_t  valid_sectors;   /* 有效扇区数 */
    uint8_t  free_sectors;    /* 非活动扇区数，含上一代 */
    uint32_t valid_entries;   /* 索引中的有效KV条目数 */
    uint32_t deleted_entries; /* 已淘汰的块头数 */
    uint32_t gc_count;        /* GC执行总次数 */
    uint32_t write_count;     /* 总写入次数 */
    uint32_t live_bytes;      /* 存活记录，含隔离项 */
    uint32_t garbage_bytes;   /* 换区可回收量，含半写封闭空间 */
    uint32_t free_bytes;      /* 两端之间的物理间隔 */
    uint32_t writable_bytes;  /* 扣除空白块头和紧急配额后的普通追加空间 */
    uint32_t reserved_bytes;  /* 当前仍可用的紧急预留量 */
    uint32_t live_limit;      /* 普通有效记录容量上限 */
    uint32_t integrity_errors;
    uint16_t index_free; /* 用户索引空槽，包含紧急键预留槽 */
    uint16_t index_reserved;
    uint16_t inconsistent_entries;
    uint16_t gc_done;  /* 已复制记录数，空闲时为 0 */
    uint16_t gc_total; /* 本次需迁移的记录数 */
} nkv_stats_t;

/* ==================== KV API ==================== */

/* 初始化相关（由port层调用） */
nkv_err_t nkv_internal_init(const nkv_flash_ops_t* ops); /* 内部初始化 */
/* 仅自动初始化空白分区。无有效区头的非空分区返回 NKV_ERR_INVALID，读失败返回 NKV_ERR_FLASH。 */
nkv_err_t nkv_scan(void);
uint8_t   nkv_is_ready(void); /* 已挂载，允许读操作 */
nkv_err_t nkv_format(void);   /* 格式化存储区 */

/* 遍历回调：返回 0 继续，非 0 停止 */
typedef uint8_t (*nkv_foreach_fn)(const char* key, const void* value, uint8_t val_len, void* ctx);

/* 基础操作 */
nkv_err_t nkv_set(const char* key, const void* value, uint8_t len);            /* 设置键值 */
nkv_err_t nkv_get(const char* key, void* buf, uint8_t size, uint8_t* out_len); /* 获取键值 */
nkv_err_t nkv_del(const char* key);                                            /* 删除键 */
uint8_t   nkv_exists(const char* key);                                         /* 检查键是否存在 */
nkv_err_t nkv_get_key_status(const char* key, nkv_key_status_t* status);       /* 绕过缓存，校验当前记录 */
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

/* 记录在 Flash 两端的占用之和，含块头、标志、CRC 及填充。 */
uint32_t nkv_record_size(uint8_t key_len, uint8_t val_len);

#ifdef __cplusplus
extern "C"
{
#endif

    /* 单实例协作式任务，每次推进一个阶段。异步受理后输入可立即复用。 */
    void      nkv_task(void);
    uint8_t   nkv_is_busy(void);
    nkv_err_t nkv_get_job_result(void);
#if NKV_JOB_CALLBACK_ENABLE
    /* 可在初始化前注册，NULL 解除。仅在 nkv_task 中通知已结束的用户请求。 */
    void nkv_set_job_callback(nkv_job_callback_t callback);
#endif
#if NKV_ASYNC_ENABLE
    nkv_err_t nkv_scan_async(void); /* 已配置 Flash 后异步挂载 */
    nkv_err_t nkv_set_async(const char* key, const void* value, uint8_t len);
    nkv_err_t nkv_del_async(const char* key);
#endif
#if NKV_IMMEDIATE_ENABLE
    /* 挂载后注册。表和字符串由调用方持有且保持不变，NULL, 0 解除限制。 */
    nkv_err_t nkv_set_immediate_keys(const char* const* keys, uint8_t count);
    uint8_t   nkv_immediate_ready(void);
    nkv_err_t nkv_set_immediate(const char* key, const void* value, uint8_t len);
#endif

#ifdef __cplusplus
}
#endif

/* ==================== 增量GC API ==================== */
#if NKV_INCREMENTAL_GC
/* 仅提交请求，不访问 Flash。NKV_OK 表示受理，空闲时用 nkv_task 推进。 */
nkv_err_t nkv_gc_request(void);
uint8_t   nkv_gc_step(uint8_t steps); /* 手动执行GC步骤 */
uint8_t   nkv_gc_active(void);        /* 获取GC状态 */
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
    {
        return NKV_ERR_INVALID;
    }
    len = strlen(str);
    if (len > NKV_MAX_VALUE_LEN)
    {
        return NKV_ERR_INVALID;
    }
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
