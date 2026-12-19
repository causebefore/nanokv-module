/**
 * @file NanoKV_test.c
 * @brief NanoKV 完整功能测试
 * @note 使用内存模拟 4 个 Flash 扇区，支持 NOR Flash 1→0 写入语义
 */

#include "NanoKV.h"

#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* ==================== 计时工具 ==================== */

#ifdef _WIN32
    #include <windows.h>
static LARGE_INTEGER g_freq;
static LARGE_INTEGER g_start;

static void console_init(void)
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    setlocale(LC_ALL, ".UTF-8");
}

static void timer_init(void)
{
    QueryPerformanceFrequency(&g_freq);
}

static void timer_start(void)
{
    QueryPerformanceCounter(&g_start);
}

static double timer_elapsed_us(void)
{
    LARGE_INTEGER end;
    QueryPerformanceCounter(&end);
    return (double) (end.QuadPart - g_start.QuadPart) * 1000000.0 / g_freq.QuadPart;
}
#else
static clock_t g_start;

static void console_init(void)
{
    setlocale(LC_ALL, "");
}

static void timer_init(void)
{
}

static void timer_start(void)
{
    g_start = clock();
}

static double timer_elapsed_us(void)
{
    return (double) (clock() - g_start) * 1000000.0 / CLOCKS_PER_SEC;
}
#endif

/* ==================== Flash 模拟层 (NOR Flash 1→0 语义) ==================== */

#define TEST_SECTOR_SIZE  (4 * 1024u) /* 每个扇区 4KB */
#define TEST_SECTOR_COUNT 4u          /* 扇区数量 4 个 */
#define TEST_FLASH_SIZE   (TEST_SECTOR_SIZE * TEST_SECTOR_COUNT)
#define TEST_AREA_SIZE    (TEST_FLASH_SIZE / 2u)
#define TEST_KEY_LIMIT(n) ((NKV_INDEX_SIZE < (n)) ? NKV_INDEX_SIZE : (n))

static uint8_t  g_flash[TEST_FLASH_SIZE];
static uint8_t  g_flash_snapshot[TEST_FLASH_SIZE];
static uint32_t g_test_pass            = 0;
static uint32_t g_test_fail            = 0;
static uint32_t g_flash_write_count    = 0;
static uint32_t g_flash_erase_count    = 0;
static uint32_t g_flash_read_fail_addr = UINT32_MAX;
static int32_t  g_flash_write_fail_at  = -1;
static int32_t  g_flash_erase_fail_at  = -1;

/* 性能统计 */
typedef struct
{
    double set_time_us;
    double get_time_us;
    double del_time_us;
    double gc_time_us;
    int    set_count;
    int    get_count;
    int    del_count;
    int    gc_count;
} perf_stats_t;

static perf_stats_t g_perf = {0};

#define PERF_ADD(field, val, operations)                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        g_perf.field##_time_us += (val);                                                                               \
        g_perf.field##_count += (operations);                                                                          \
    }                                                                                                                  \
    while (0)

/* 测试断言宏 */
#define TEST_ASSERT(cond, msg)                                                                                         \
    do                                                                                                                 \
    {                                                                                                                  \
        if (cond)                                                                                                      \
        {                                                                                                              \
            g_test_pass++;                                                                                             \
            printf("  [PASS] %s\n", msg);                                                                              \
        }                                                                                                              \
        else                                                                                                           \
        {                                                                                                              \
            g_test_fail++;                                                                                             \
            printf("  [FAIL] %s\n", msg);                                                                              \
        }                                                                                                              \
    }                                                                                                                  \
    while (0)

static int flash_range_check(uint32_t addr, uint32_t len)
{
    if (addr >= TEST_FLASH_SIZE || len > TEST_FLASH_SIZE - addr)
        return -1;
    return 0;
}

static void flash_snapshot_save(void)
{
    memcpy(g_flash_snapshot, g_flash, TEST_FLASH_SIZE);
}

static void flash_snapshot_restore(void)
{
    memcpy(g_flash, g_flash_snapshot, TEST_FLASH_SIZE);
}

static void flash_fault_reset(void)
{
    g_flash_read_fail_addr = UINT32_MAX;
    g_flash_write_fail_at  = -1;
    g_flash_erase_fail_at  = -1;
}

static int mock_flash_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    if (addr <= g_flash_read_fail_addr && g_flash_read_fail_addr - addr < len)
    {
        g_flash_read_fail_addr = UINT32_MAX;
        return -1;
    }
    if (flash_range_check(addr, len) != 0)
        return -1;
    memcpy(buf, &g_flash[addr], len);
    return 0;
}

/* NOR Flash: 只能清除位(1→0), 不能设置位(0→1) */
static int mock_flash_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    if (addr >= TEST_FLASH_SIZE || len > TEST_FLASH_SIZE || addr + len > TEST_FLASH_SIZE)
    {
        printf("[FLASH_ERROR] Write out of bounds: addr=%u, len=%u, flash_size=%u\n",
               (unsigned) addr,
               (unsigned) len,
               (unsigned) TEST_FLASH_SIZE);
        return -1;
    }

    g_flash_write_count++;

    /* 故障注入检查 */
    if (g_flash_write_fail_at > 0)
    {
        g_flash_write_fail_at--;
        if (g_flash_write_fail_at == 0)
        {
            g_flash_write_fail_at = -1;
            return -1; /* 模拟 Flash 写入失败 */
        }
    }

    /* NOR Flash 1→0 语义: 使用 AND 操作 */
    for (uint32_t i = 0; i < len; i++)
        g_flash[addr + i] &= buf[i];

    return 0;
}

static int mock_flash_erase(uint32_t addr)
{
    if (addr >= TEST_FLASH_SIZE)
        return -1;

    g_flash_erase_count++;

    /* 故障注入检查 */
    if (g_flash_erase_fail_at > 0)
    {
        g_flash_erase_fail_at--;
        if (g_flash_erase_fail_at == 0)
        {
            g_flash_erase_fail_at = -1;
            return -1; /* 模拟 Flash 擦除失败 */
        }
    }

    uint32_t sector_index = addr / TEST_SECTOR_SIZE;
    uint32_t base         = sector_index * TEST_SECTOR_SIZE;
    memset(&g_flash[base], 0xFF, TEST_SECTOR_SIZE);
    return 0;
}

static void build_flash_ops(nkv_flash_ops_t* ops)
{
    ops->read         = mock_flash_read;
    ops->write        = mock_flash_write;
    ops->erase        = mock_flash_erase;
    ops->base         = 0;
    ops->sector_size  = TEST_SECTOR_SIZE;
    ops->sector_count = TEST_SECTOR_COUNT;
    ops->align        = 4;
}

static nkv_err_t reinit_nkv(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    nkv_err_t err = nkv_internal_init(&ops);
    if (err != NKV_OK)
        return err;
    return nkv_scan();
}

static void print_usage(void)
{
    uint32_t used = 0, total = 0;
    nkv_get_usage(&used, &total);
    printf("  [INFO] used=%u bytes, total=%u bytes, %.1f%%\n",
           (unsigned) used,
           (unsigned) total,
           total ? (used * 100.0f / total) : 0.0f);
}

static void print_perf_summary(void)
{
    printf("\n========== 性能统计 ==========\n");
    if (g_perf.set_count > 0)
        printf("  SET: count=%d, total=%.1fus, avg=%.2fus\n",
               g_perf.set_count,
               g_perf.set_time_us,
               g_perf.set_time_us / g_perf.set_count);
    if (g_perf.get_count > 0)
        printf("  GET: count=%d, total=%.1fus, avg=%.2fus\n",
               g_perf.get_count,
               g_perf.get_time_us,
               g_perf.get_time_us / g_perf.get_count);
    if (g_perf.del_count > 0)
        printf("  DEL: count=%d, total=%.1fus, avg=%.2fus\n",
               g_perf.del_count,
               g_perf.del_time_us,
               g_perf.del_time_us / g_perf.del_count);
    if (g_perf.gc_count > 0)
        printf("   GC: count=%d, total=%.1fus, avg=%.2fus\n",
               g_perf.gc_count,
               g_perf.gc_time_us,
               g_perf.gc_time_us / g_perf.gc_count);
    printf("================================\n");
}

/* ==================== 现有测试用例 (1-14) ==================== */

/* 1. KV 基础读写测试 */
static void test_kv_basic(void)
{
    printf("\n=== 1. KV 基础读写测试 ===\n");

    nkv_err_t err;
    uint32_t  vol = 50;
    uint32_t  read_vol;
    uint8_t   len;

    /* 写入 */
    err = nkv_set("volume", &vol, sizeof(vol));
    TEST_ASSERT(err == NKV_OK, "nkv_set(volume=50)");

    /* 读取 */
    err = nkv_get("volume", &read_vol, sizeof(read_vol), &len);
    TEST_ASSERT(err == NKV_OK && read_vol == 50 && len == 4, "nkv_get(volume) == 50");

    /* 更新 */
    vol = 80;
    err = nkv_set("volume", &vol, sizeof(vol));
    TEST_ASSERT(err == NKV_OK, "nkv_set(volume=80)");

    err = nkv_get("volume", &read_vol, sizeof(read_vol), &len);
    TEST_ASSERT(err == NKV_OK && read_vol == 80, "nkv_get(volume) == 80 after update");

    /* 存在性检查 */
    TEST_ASSERT(nkv_exists("volume") == 1, "nkv_exists(volume) == 1");
    TEST_ASSERT(nkv_exists("nonexist") == 0, "nkv_exists(nonexist) == 0");

    /* 删除 */
    err = nkv_del("volume");
    TEST_ASSERT(err == NKV_OK, "nkv_del(volume)");
    TEST_ASSERT(nkv_exists("volume") == 0, "nkv_exists(volume) == 0 after delete");

    print_usage();
}

/* 2. KV 默认值测试 */
static void test_kv_defaults(void)
{
    printf("\n=== 2. KV 默认值测试 ===\n");

    /* 定义默认值表 */
    static uint32_t def_brightness = 100;
    static uint8_t  def_mode       = 1;

    static const nkv_default_t defaults[] = {
        {.key = "brightness", .value = &def_brightness, .len = sizeof(def_brightness)},
        {.key = "mode",       .value = &def_mode,       .len = sizeof(def_mode)      },
    };

    nkv_set_defaults(defaults, sizeof(defaults) / sizeof(defaults[0]));
    TEST_ASSERT(nkv_find_default("brightness") == &defaults[0], "Default table registered");

    /* 注册时会自动同步默认值，先确认实际走的是缺失键回退路径。 */
    TEST_ASSERT(nkv_del("brightness") == NKV_OK && !nkv_exists("brightness"), "Remove synced value before fallback");
    uint32_t  brightness = 0;
    uint8_t   len;
    nkv_err_t err = nkv_get_default("brightness", &brightness, sizeof(brightness), &len);
    TEST_ASSERT(err == NKV_OK && brightness == 100, "nkv_get_default(brightness) == 100");

    /* 写入新值后，get_default 应返回新值 */
    brightness = 50;
    TEST_ASSERT(nkv_set("brightness", &brightness, sizeof(brightness)) == NKV_OK, "Override default brightness");
    brightness = 0;
    err        = nkv_get_default("brightness", &brightness, sizeof(brightness), &len);
    TEST_ASSERT(err == NKV_OK && brightness == 50, "nkv_get_default(brightness) == 50 after set");

    /* 重置单个键 */
    err = nkv_reset_key("brightness");
    TEST_ASSERT(err == NKV_OK, "nkv_reset_key(brightness)");

    brightness = 0;
    err        = nkv_get("brightness", &brightness, sizeof(brightness), &len);
    TEST_ASSERT(err == NKV_OK && brightness == 100, "brightness == 100 after reset");

    /* 查找默认值 */
    const nkv_default_t* def = nkv_find_default("mode");
    TEST_ASSERT(def != NULL && *(uint8_t*) def->value == 1, "nkv_find_default(mode)");

    print_usage();
}

/* 3. 缓存功能测试 */
#if NKV_CACHE_ENABLE
static void test_cache(void)
{
    printf("\n=== 3. 缓存功能测试 ===\n");

    /* 写入并读取多次以触发缓存 */
    uint32_t data = 12345;
    nkv_cache_clear();
    TEST_ASSERT(nkv_set("cached_key", &data, sizeof(data)) == NKV_OK, "Write cached value");

    uint32_t read_data;
    uint8_t  len;
    int      i;
    for (i = 0; i < 10; i++)
    {
        if (nkv_get("cached_key", &read_data, sizeof(read_data), &len) != NKV_OK || len != sizeof(data) ||
            read_data != data)
        {
            break;
        }
    }
    TEST_ASSERT(i == 10, "Every cached read returns the full value");

    /* 获取缓存统计 */
    nkv_cache_stats_t stats;
    nkv_cache_stats(&stats);
    printf("  [INFO] Cache: hits=%u, misses=%u, hit_rate=%.1f%%\n",
           (unsigned) stats.hit_count,
           (unsigned) stats.miss_count,
           stats.hit_rate);

    TEST_ASSERT(stats.hit_count == 10, "Each read after set is a cache hit");

    /* 清除缓存 */
    nkv_cache_clear();
    nkv_cache_stats(&stats);
    TEST_ASSERT(stats.hit_count == 0 && stats.miss_count == 0, "Cache statistics cleared");

    print_usage();
}
#endif

/* 4. 对齐验证测试 */
static void test_alignment(void)
{
    printf("\n=== 4. 对齐验证测试 ===\n");

    nkv_instance_t* inst  = nkv_get_instance();
    uint32_t        align = inst->flash.align;

    /* 4 字节对齐时，每次追加从低端占用 16 字节，从高端取走对齐后的键值与 CRC。 */
    TEST_ASSERT(nkv_format() == NKV_OK, "Format before checking both allocation cursors");
    TEST_ASSERT(inst->write_offset == NKV_AREA_HDR_SIZE && inst->data_offset == TEST_AREA_SIZE,
                "Empty area starts at both ends");
    const uint8_t lengths[] = {1, 2, 5, 7};
    uint8_t       value[7]  = {0};
    for (unsigned i = 0; i < sizeof(lengths); i++)
    {
        uint32_t header = inst->write_offset;
        uint32_t data   = inst->data_offset;
        char     key[]  = "al0";
        key[2]          = (char) ('0' + i);
        TEST_ASSERT(nkv_set(key, value, lengths[i]) == NKV_OK, "Append value with varying length");
        TEST_ASSERT(inst->write_offset == header + 16 && inst->data_offset < data && inst->write_offset % align == 0 &&
                        inst->data_offset % align == 0,
                    "Aligned metadata and payload grow towards each other");
        TEST_ASSERT(inst->write_offset - header + data - inst->data_offset == nkv_record_size(3, lengths[i]),
                    "Reported footprint includes both flags and payload padding");
    }
    print_usage();
}

/* 重复更新直到空间不足，要求同步 GC 确实完成一次，或把驱动错误原样返回。 */
static nkv_err_t write_until_gc(void)
{
    nkv_instance_t* inst       = nkv_get_instance();
    uint32_t        before     = inst->gc_count;
    uint8_t         value[128] = {0};
    for (uint32_t i = 0; i < TEST_FLASH_SIZE / sizeof(value); i++)
    {
        value[0]      = (uint8_t) i;
        nkv_err_t err = nkv_set("gc_fill", value, sizeof(value));
        if (err != NKV_OK || inst->gc_count > before)
        {
            return err;
        }
    }
    return NKV_ERR_NO_SPACE;
}

/* 5. 写满活动区触发同步 GC */
static void test_full_gc(void)
{
    printf("\n=== 5. 全量 GC 测试 ===\n");

    nkv_instance_t* inst = nkv_get_instance();
    TEST_ASSERT(nkv_format() == NKV_OK, "Format before full GC");
    uint32_t seq      = inst->sector_seq;
    uint32_t gc_count = inst->gc_count;

    /* 按索引容量安排完整轮次，保证写入量超过一个活动区。 */
    const int count  = TEST_KEY_LIMIT(100);
    const int writes = (200 + count - 1) / count * count;
    char      key[16];
    uint8_t   val[32];
    memset(val, 0x55, sizeof(val));
    int i;
    for (i = 0; i < writes; i++)
    {
        snprintf(key, sizeof(key), "fgc%d", i % count);
        val[0] = (uint8_t) i;
        if (nkv_set(key, val, sizeof(val)) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(i == writes, "All updates succeed across full GC");
    TEST_ASSERT(inst->gc_count > gc_count && inst->sector_seq > seq, "Full GC commits a newer area");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Reboot after full GC succeeds");

    uint8_t read_val[sizeof(val)];
    uint8_t len;
    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "fgc%d", i);
        val[0] = (uint8_t) (writes - count + i);
        if (nkv_get(key, read_val, sizeof(read_val), &len) != NKV_OK || len != sizeof(val) ||
            memcmp(val, read_val, sizeof(val)) != 0)
        {
            break;
        }
    }
    TEST_ASSERT(i == count, "All latest values survive full GC and reboot");
    print_usage();
}

#if NKV_INCREMENTAL_GC
/* 6. 手动分步 GC 只在目标区完成提交后切换活动区 */
static void test_incremental_gc_detail(void)
{
    printf("\n=== 6. 增量 GC 详细测试 ===\n");

    nkv_instance_t* inst = nkv_get_instance();
    TEST_ASSERT(nkv_format() == NKV_OK, "Format before incremental GC");
    uint8_t  initial_sector = inst->active_sector;
    uint32_t gc_count       = inst->gc_count;

    const int count = TEST_KEY_LIMIT(100);
    char      key[16];
    uint8_t   val[48];
    memset(val, 0xAA, sizeof(val));
    int i;
    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "igc%d", i);
        val[0] = (uint8_t) i;
        if (nkv_set(key, val, sizeof(val)) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(i == count, "Populate incremental GC source");
    val[0] = 100;
    TEST_ASSERT(nkv_set("igc0", val, sizeof(val)) == NKV_OK, "Create an obsolete record");
    TEST_ASSERT(nkv_gc_step(1) == 1 && nkv_gc_active(), "One GC step leaves migration in progress");
    TEST_ASSERT(inst->active_sector == initial_sector && inst->gc_count == gc_count,
                "Source remains active while copying");

    for (i = 0; i < 4 * count + 8 && nkv_gc_active(); i++)
    {
        nkv_gc_step(1);
    }
    TEST_ASSERT(!nkv_gc_active() && nkv_get_job_result() == NKV_OK && inst->gc_count == gc_count + 1 &&
                    inst->active_sector != initial_sector,
                "Incremental GC commits exactly one new area");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Scan the new area");

    uint8_t read_val[sizeof(val)];
    uint8_t len;
    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "igc%d", i);
        val[0] = (uint8_t) (i == 0 ? 100 : i);
        if (nkv_get(key, read_val, sizeof(read_val), &len) != NKV_OK || len != sizeof(val) ||
            memcmp(val, read_val, sizeof(val)) != 0)
        {
            break;
        }
    }
    TEST_ASSERT(i == count, "All latest values survive incremental GC");
    print_usage();
}
#endif

/* 7. 多键写入与读取测试 */
static void test_multi_keys(void)
{
    printf("\n=== 7. 多键写入与读取测试 ===\n");

    TEST_ASSERT(nkv_format() == NKV_OK, "Reset the index before testing mixed types");
    /* 写入多个不同类型的键 */
    uint8_t  u8_val    = 255;
    uint16_t u16_val   = 65535;
    uint32_t u32_val   = 0xDEADBEEF;
    char     str_val[] = "Hello";

    TEST_ASSERT(nkv_set("u8_key", &u8_val, sizeof(u8_val)) == NKV_OK, "Write uint8_t");
    TEST_ASSERT(nkv_set("u16_key", &u16_val, sizeof(u16_val)) == NKV_OK, "Write uint16_t");
    TEST_ASSERT(nkv_set("u32_key", &u32_val, sizeof(u32_val)) == NKV_OK, "Write uint32_t");
    TEST_ASSERT(nkv_set("str_key", str_val, sizeof(str_val)) == NKV_OK, "Write string");

    /* 读取并验证 */
    uint8_t  r_u8;
    uint16_t r_u16;
    uint32_t r_u32;
    char     r_str[16];
    uint8_t  len;

    TEST_ASSERT(nkv_get("u8_key", &r_u8, sizeof(r_u8), &len) == NKV_OK && len == sizeof(u8_val) && r_u8 == u8_val,
                "u8_key == 255");
    TEST_ASSERT(nkv_get("u16_key", &r_u16, sizeof(r_u16), &len) == NKV_OK && len == sizeof(u16_val) && r_u16 == u16_val,
                "u16_key == 65535");
    TEST_ASSERT(nkv_get("u32_key", &r_u32, sizeof(r_u32), &len) == NKV_OK && len == sizeof(u32_val) && r_u32 == u32_val,
                "u32_key == 0xDEADBEEF");
    TEST_ASSERT(nkv_get("str_key", r_str, sizeof(r_str), &len) == NKV_OK && len == sizeof(str_val) &&
                    memcmp(r_str, str_val, sizeof(str_val)) == 0,
                "str_key == 'Hello'");

    print_usage();
}

/* 8. 性能基准测试 */
static void test_performance_benchmark(void)
{
    printf("\n=== 8. 性能基准测试 ===\n");

    TEST_ASSERT(nkv_format() == NKV_OK, "Format before performance test");

    char     key[16];
    uint32_t val;
    uint8_t  len;
    double   elapsed;
    int      count      = TEST_KEY_LIMIT(100);
    int      successful = 0;

    /* SET 性能测试 */
    timer_start();
    for (int i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "perf%d", i);
        val = i * 1000;
        successful += nkv_set(key, &val, sizeof(val)) == NKV_OK;
    }
    elapsed = timer_elapsed_us();
    printf("  [PERF] SET %d entries: %.1fus total, %.2fus/op\n", count, elapsed, elapsed / count);
    PERF_ADD(set, elapsed, count);

    /* GET 性能测试 */
    timer_start();
    for (int i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "perf%d", i);
        successful +=
            nkv_get(key, &val, sizeof(val), &len) == NKV_OK && len == sizeof(val) && val == (uint32_t) i * 1000;
    }
    elapsed = timer_elapsed_us();
    printf("  [PERF] GET %d entries: %.1fus total, %.2fus/op\n", count, elapsed, elapsed / count);
    PERF_ADD(get, elapsed, count);

    /* DEL 性能测试 */
    timer_start();
    for (int i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "perf%d", i);
        successful += nkv_del(key) == NKV_OK;
    }
    elapsed = timer_elapsed_us();
    printf("  [PERF] DEL %d entries: %.1fus total, %.2fus/op\n", count, elapsed, elapsed / count);
    PERF_ADD(del, elapsed, count);

    TEST_ASSERT(successful == 3 * count, "All benchmark operations succeed");
    print_usage();
}

/* 9. 多次写满活动区，验证双区反复轮换 */
#if NKV_INCREMENTAL_GC
static void test_incremental_gc_full(void)
{
    printf("\n=== 9. 双区轮换测试 ===\n");

    TEST_ASSERT(nkv_format() == NKV_OK, "Format before repeated GC");
    nkv_instance_t* inst   = nkv_get_instance();
    uint32_t        before = inst->gc_count;
    char            key[16];
    uint8_t         val[32];
    memset(val, 0xBB, sizeof(val));
    int       i;
    const int count  = TEST_KEY_LIMIT(20);
    const int rounds = (600 + count - 1) / count;
    for (i = 0; i < rounds * count; i++)
    {
        snprintf(key, sizeof(key), "gc3_%d", i % count);
        val[0] = (uint8_t) (i / count);
        if (nkv_set(key, val, sizeof(val)) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(i == rounds * count, "All writes across multiple area swaps succeed");
    TEST_ASSERT(inst->gc_count >= before + 3, "Both areas are reused");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Reboot after multiple area swaps succeeds");
    uint8_t read_val[sizeof(val)];
    uint8_t len;
    val[0] = (uint8_t) (rounds - 1);
    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "gc3_%d", i);
        if (nkv_get(key, read_val, sizeof(read_val), &len) != NKV_OK || len != sizeof(val) ||
            memcmp(val, read_val, sizeof(val)) != 0)
        {
            break;
        }
    }
    TEST_ASSERT(i == count, "Last round of all keys survives repeated GC");
    print_usage();
}
#endif

/* 10. 配置版本自动同步测试 */
static void test_version_sync(void)
{
    printf("\n=== 10. 配置版本自动同步测试 ===\n");

    /* 重新初始化，模拟新版本启动 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize and scan simulated Flash");

    /* 定义默认值 */
    static uint32_t def_volume = 50;
    static uint8_t  def_mode   = 2;

    static const nkv_default_t defaults[] = {
        {.key = "sync_vol",  .value = &def_volume, .len = sizeof(def_volume)},
        {.key = "sync_mode", .value = &def_mode,   .len = sizeof(def_mode)  },
    };

    /* 设置默认值并触发同步 */
    printf("  [INFO] Setting defaults (should trigger sync)...\n");
    fflush(stdout);
    nkv_set_defaults(defaults, 2);

    /* 验证默认值已写入 */
    uint32_t  read_vol = 0;
    uint8_t   len;
    nkv_err_t err = nkv_get("sync_vol", &read_vol, sizeof(read_vol), &len);
    TEST_ASSERT(err == NKV_OK && read_vol == 50, "sync_vol synced to 50");

    uint8_t read_mode = 0;
    err               = nkv_get("sync_mode", &read_mode, sizeof(read_mode), &len);
    TEST_ASSERT(err == NKV_OK && read_mode == 2, "sync_mode synced to 2");
    TEST_ASSERT(nkv_get_instance()->index_count == 3, "Two default keys and the version use three slots");

    /* 再次设置同一版本的默认值，不应覆盖已有修改。 */
    TEST_ASSERT(nkv_set_u32("sync_vol", 100) == NKV_OK, "Update synced value");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Reboot before syncing defaults again");
    nkv_set_defaults(defaults, 2);
    TEST_ASSERT(nkv_get_u32("sync_vol", &read_vol) == NKV_OK && read_vol == 100, "Preserve user value after re-sync");

    print_usage();
}

/* 11. 模拟记录尚未写完时掉电 */
static void test_power_fail_safety(void)
{
    printf("\n=== 11. 掉电安全测试 ===\n");

    /* 重新初始化 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize and scan simulated Flash");

    /* 写入一个值 */
    uint32_t original = 12345;
    TEST_ASSERT(nkv_set("pf_key", &original, sizeof(original)) == NKV_OK, "Seed original value");

    printf("  [INFO] Simulating power failure during write...\n");

    /* 让真实驱动流程先写入块头，在数据阶段只保留键的前四字节。 */
    nkv_instance_t* inst   = nkv_get_instance();
    uint32_t        header = inst->write_offset;
    uint32_t        data   = inst->data_offset - 12; /* 6 字节键、4 字节值、2 字节 CRC */
    g_flash_write_fail_at  = 2;
    TEST_ASSERT(nkv_set_u32("dirty!", 99999) == NKV_ERR_FLASH, "Interrupt payload write");
    flash_fault_reset();
    nkv_entry_t entry;
    memcpy(&entry, g_flash + header, sizeof(entry));
    TEST_ASSERT(entry.data_offset == data && entry.key_len == 6 && entry.val_len == 4, "Header precedes data write");
    TEST_ASSERT(mock_flash_write(data, (const uint8_t*) "dirt", 4) == 0, "Program only the first payload unit");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Reboot after a torn record");

    /* 验证原始数据仍然可读 */
    uint32_t  read_val = 0;
    uint8_t   len;
    nkv_err_t err = nkv_get("pf_key", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == 12345, "Original data preserved after power fail");

    /* 验证脏数据不可读（应该被清理或跳过） */
    err = nkv_get("dirty!", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_ERR_NOT_FOUND, "Torn entry without VALID is invisible");

    print_usage();
}

/* ==================== Group A: Flash Physical (15-17) ==================== */

/* A1: Flash 1→0 写入语义测试 */
static void test_flash_write_1to0(void)
{
    printf("\n=== 12. Flash 1->0 写入语义测试 ===\n");

    /* 擦除测试区域 */
    mock_flash_erase(0);

    uint8_t test_addr = 100;

    /* 测试1: 写入 0xF0，再写入 0x0F，结果应为 0x00 */
    uint8_t val1 = 0xF0;
    uint8_t val2 = 0x0F;
    mock_flash_write(test_addr, &val1, 1);
    mock_flash_write(test_addr, &val2, 1);
    TEST_ASSERT(g_flash[test_addr] == 0x00, "0xF0 & 0x0F = 0x00");

    /* 测试2: 写入 0xAA，再写入 0x55，结果应为 0x00 */
    mock_flash_erase(0);
    val1 = 0xAA;
    val2 = 0x55;
    mock_flash_write(test_addr, &val1, 1);
    mock_flash_write(test_addr, &val2, 1);
    TEST_ASSERT(g_flash[test_addr] == 0x00, "0xAA & 0x55 = 0x00");

    /* 测试3: 验证中间状态 */
    mock_flash_erase(0);
    val1 = 0xFF;
    val2 = 0x7F;
    mock_flash_write(test_addr, &val1, 1);
    mock_flash_write(test_addr, &val2, 1);
    TEST_ASSERT(g_flash[test_addr] == 0x7F, "0xFF & 0x7F = 0x7F");

    print_usage();
}

/* A2: Flash 位无法翻转测试 */
static void test_flash_no_bit_flip(void)
{
    printf("\n=== 13. Flash 位无法翻转测试 ===\n");

    /* 擦除测试区域 */
    mock_flash_erase(0);

    uint8_t test_addr = 200;

    /* 写入 0x00（所有位清零） */
    uint8_t val = 0x00;
    mock_flash_write(test_addr, &val, 1);
    TEST_ASSERT(g_flash[test_addr] == 0x00, "After write 0x00");

    /* 尝试写入 0xFF（尝试将位翻回1） */
    val = 0xFF;
    mock_flash_write(test_addr, &val, 1);
    TEST_ASSERT(g_flash[test_addr] == 0x00, "Still 0x00 after write 0xFF (no bit flip)");

    /* 尝试部分翻转 */
    mock_flash_erase(0);
    val = 0x0F;
    mock_flash_write(test_addr, &val, 1);
    TEST_ASSERT(g_flash[test_addr] == 0x0F, "After write 0x0F");

    val = 0xF0;
    mock_flash_write(test_addr, &val, 1);
    TEST_ASSERT(g_flash[test_addr] == 0x00, "0x0F & 0xF0 = 0x00");

    print_usage();
}

/* A3: Flash 擦除计数测试 */
static void test_flash_erase_counting(void)
{
    printf("\n=== 14. Flash 擦除计数测试 ===\n");

    uint32_t erase_count_before = g_flash_erase_count;

    /* 擦除扇区0 */
    mock_flash_erase(0);
    TEST_ASSERT(g_flash_erase_count == erase_count_before + 1, "Erase count incremented");

    /* 验证扇区内容为 0xFF */
    uint8_t all_ff = 1;
    for (uint32_t i = 0; i < TEST_SECTOR_SIZE; i++)
    {
        if (g_flash[i] != 0xFF)
        {
            all_ff = 0;
            break;
        }
    }
    TEST_ASSERT(all_ff == 1, "Sector is all 0xFF after erase");

    /* 写入一些数据 */
    uint8_t test_data[16] = {0xAA, 0xBB, 0xCC, 0xDD};
    mock_flash_write(100, test_data, sizeof(test_data));
    TEST_ASSERT(g_flash[100] == 0xAA, "Data written correctly");

    /* 再次擦除 */
    erase_count_before = g_flash_erase_count;
    mock_flash_erase(0);
    TEST_ASSERT(g_flash_erase_count == erase_count_before + 1, "Erase count incremented again");

    /* 再次验证 0xFF */
    all_ff = 1;
    for (uint32_t i = 0; i < TEST_SECTOR_SIZE; i++)
    {
        if (g_flash[i] != 0xFF)
        {
            all_ff = 0;
            break;
        }
    }
    TEST_ASSERT(all_ff == 1, "Sector is all 0xFF after second erase");

    print_usage();
}

/* ==================== Group B: Power-fail Safety (18-21) ==================== */

/* B1: KV 写入掉电安全测试 */
static void test_powerfail_kv_set(void)
{
    printf("\n=== 15. KV 写入掉电安全测试 ===\n");

    /* 重新初始化 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize and scan simulated Flash");

    /* 写入原始值 */
    uint32_t original = 12345;
    TEST_ASSERT(nkv_set("pf_key", &original, sizeof(original)) == NKV_OK, "Seed original value");

    /* 保存快照 */
    flash_snapshot_save();

    /* 分别在块头、数据和提交 VALID 时失败，保留故障现场重启。 */
    for (int32_t fail_at = 1; fail_at <= 3; fail_at++)
    {
        flash_snapshot_restore();
        TEST_ASSERT(reinit_nkv() == NKV_OK, "Reload baseline before a failed write");
        g_flash_write_fail_at = fail_at;
        TEST_ASSERT(nkv_set_u32("pf_key", 99999) == NKV_ERR_FLASH && g_flash_write_fail_at == -1,
                    "Injected write failure is reached and reported");
        flash_fault_reset();
        TEST_ASSERT(reinit_nkv() == NKV_OK, "Scan succeeds after a failed write");
        uint32_t read_val = 0;
        TEST_ASSERT(nkv_get_u32("pf_key", &read_val) == NKV_OK && read_val == original,
                    "Original value survives interrupted write");
    }
    print_usage();
}

typedef struct
{
    uint32_t value;
    uint8_t  updates;
    uint8_t  deletes;
} cleanup_foreach_t;

static uint8_t cleanup_foreach_cb(const char* key, const void* value, uint8_t len, void* ctx)
{
    cleanup_foreach_t* result = ctx;
    if (strcmp(key, "upd_pf") == 0)
    {
        result->updates++;
        if (len == sizeof(result->value))
            memcpy(&result->value, value, len);
    }
    else if (strcmp(key, "del_pf") == 0)
    {
        result->deletes++;
    }
    return 0;
}

/* B2: 更新提交后旧条目清理失败，GC 后仍保留新值 */
static void test_update_cleanup_failure_gc_keeps_new_value(void)
{
    printf("\n=== 16. 更新清理失败后 GC 保留新值测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize and scan simulated Flash");

    uint32_t old_val = 1111;
    uint32_t new_val = 2222;
    uint32_t read_val;
    uint8_t  len;

    nkv_err_t err = nkv_set("upd_pf", &old_val, sizeof(old_val));
    TEST_ASSERT(err == NKV_OK, "initial value write succeeds");

    /* 块头、数据、有效标志都写完后，让旧记录失效标志的写入失败。 */
    g_flash_write_fail_at = 4;
    err                   = nkv_set("upd_pf", &new_val, sizeof(new_val));
    TEST_ASSERT(g_flash_write_fail_at == -1 && err == NKV_ERR_COMMITTED, "Update committed before cleanup failed");
    flash_fault_reset();

    err = nkv_get("upd_pf", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == new_val, "new value is visible after cleanup failure");

    TEST_ASSERT(nkv_set_u32("del_pf", old_val) == NKV_OK, "initial value for deletion is written");
    g_flash_write_fail_at = 4;
    err                   = nkv_del("del_pf");
    TEST_ASSERT(g_flash_write_fail_at == -1 && err == NKV_ERR_COMMITTED, "Deletion committed before cleanup failed");
    flash_fault_reset();

    cleanup_foreach_t result = {0};
    err                      = nkv_foreach(cleanup_foreach_cb, &result);
    TEST_ASSERT(err == NKV_OK && result.updates == 1 && result.value == new_val, "foreach returns only the new value");
    TEST_ASSERT(err == NKV_OK && result.deletes == 0, "foreach skips the deleted key");

    /* 模拟重启，不恢复快照，保留 Flash 上真实的重复 VALID 状态。 */
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize and scan simulated Flash");
    err = nkv_get("upd_pf", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == new_val, "new value is visible after reboot");

    TEST_ASSERT(write_until_gc() == NKV_OK, "GC completed after cleanup failures");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "reboot after GC succeeds");
    err = nkv_get("upd_pf", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == new_val, "new value survives later GC");
    TEST_ASSERT(nkv_get_u32("del_pf", &read_val) == NKV_ERR_NOT_FOUND, "deleted key stays absent after GC");

    print_usage();
}

/* 探测空片、读取区头、块头或数据失败时，不得擦写 Flash。 */
static void test_scan_read_failure(void)
{
    memset(g_flash, 0xFF, sizeof(g_flash));
    uint32_t writes        = g_flash_write_count;
    uint32_t erases        = g_flash_erase_count;
    g_flash_read_fail_addr = TEST_FLASH_SIZE - 1;
    TEST_ASSERT(reinit_nkv() == NKV_ERR_FLASH && g_flash_read_fail_addr == UINT32_MAX && !nkv_is_ready(),
                "Blank check fails at the last byte and leaves storage offline");
    TEST_ASSERT(g_flash_write_count == writes && g_flash_erase_count == erases,
                "Failed blank check never programs or erases");
    flash_fault_reset();
    TEST_ASSERT(nkv_scan() == NKV_OK && nkv_is_ready(), "Retry blank check without reinitializing the driver");
    TEST_ASSERT(nkv_set_u32("x", 123) == NKV_OK, "persist a value before restart");
    flash_snapshot_save();
    const uint32_t fail_at[] = {0,
                                TEST_AREA_SIZE,
                                NKV_AREA_HDR_SIZE,
                                nkv_get_instance()->data_offset,
                                nkv_get_instance()->write_offset};
    for (size_t i = 0; i < sizeof(fail_at) / sizeof(fail_at[0]); i++)
    {
        writes                 = g_flash_write_count;
        erases                 = g_flash_erase_count;
        g_flash_read_fail_addr = fail_at[i];
        TEST_ASSERT(reinit_nkv() == NKV_ERR_FLASH && g_flash_read_fail_addr == UINT32_MAX && !nkv_is_ready(),
                    "Scan hits the requested read fault and leaves storage offline");
        flash_fault_reset();
        TEST_ASSERT(g_flash_write_count == writes && g_flash_erase_count == erases,
                    "Failed scan never programs or erases");
        TEST_ASSERT(memcmp(g_flash, g_flash_snapshot, sizeof(g_flash)) == 0, "failed scan preserves Flash");
        TEST_ASSERT(nkv_scan() == NKV_OK && nkv_is_ready(), "Retry scan without reinitializing the driver");
        uint32_t value = 0;
        TEST_ASSERT(nkv_get_u32("x", &value) == NKV_OK && value == 123, "Retry recovers the original value");
    }
}

/* 同步默认值时读取失败，不应把已有配置当作缺失，也不能写入新版本号。 */
static void test_default_lookup_read_failure(void)
{
    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize and scan simulated Flash");
    TEST_ASSERT(nkv_set_u32("x", 99) == NKV_OK, "save user value before syncing defaults");
    const uint32_t      factory    = 25;
    const nkv_default_t defaults[] = {
        {"x", &factory, sizeof(factory)}
    };
    uint32_t writes        = g_flash_write_count;
    g_flash_read_fail_addr = nkv_get_instance()->data_offset;
    nkv_set_defaults(defaults, 1);
    TEST_ASSERT(g_flash_read_fail_addr == UINT32_MAX && g_flash_write_count == writes,
                "failed lookup leaves user value and version untouched");
    flash_fault_reset();
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Reboot after interrupted defaults sync");
    uint32_t value;
    TEST_ASSERT(nkv_get_u32("x", &value) == NKV_OK && value == 99, "default does not replace user value");
}

/* 目标区开始写入记录时注入失败，不能让普通写入故障冒充 GC 故障。 */
static int fail_first_copy(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    if (addr >= TEST_AREA_SIZE + NKV_AREA_HDR_SIZE)
    {
        nkv_get_instance()->flash.write = mock_flash_write;
        return -1;
    }
    return mock_flash_write(addr, buf, len);
}

/* B3: GC 掉电安全测试 */
static void test_powerfail_gc(void)
{
    printf("\n=== 16. GC 掉电安全测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize GC source");
    const int count = TEST_KEY_LIMIT(51) - 1; /* 为 gc_fill 留一个槽。 */
    char      key[16];
    int       i;
    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "gc_pf_%d", i);
        if (nkv_set_u32(key, (uint32_t) i) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(i == count, "Populate source keys before interrupted GC");

    nkv_instance_t* inst = nkv_get_instance();
    inst->flash.write    = fail_first_copy;
    TEST_ASSERT(write_until_gc() == NKV_ERR_FLASH, "Synchronous GC reports a failed copy");
    TEST_ASSERT(inst->flash.write == mock_flash_write && inst->gc_count == 0, "Failure hit target before commit");
    TEST_ASSERT(reinit_nkv() == NKV_OK && inst->active_sector == 0, "Reboot selects the original committed area");

    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "gc_pf_%d", i);
        uint32_t read_val = 0;
        if (nkv_get_u32(key, &read_val) != NKV_OK || read_val != (uint32_t) i)
        {
            break;
        }
    }
    TEST_ASSERT(i == count, "All source keys survive interrupted GC");
    TEST_ASSERT(write_until_gc() == NKV_OK, "Retry GC successfully after interrupted copy");
    print_usage();
}

/* B4: 第一次擦除失败时，原数据仍应能被挂载，允许显式重试格式化。 */
static void test_powerfail_format(void)
{
    printf("\n=== 17. Format 掉电安全测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize before failed format");
    TEST_ASSERT(nkv_set_u32("format_test_key", 0xDEADBEEF) == NKV_OK, "Write before failed format");
    g_flash_erase_fail_at = 1;
    TEST_ASSERT(nkv_format() == NKV_ERR_FLASH, "Format reports the failed first erase");
    flash_fault_reset();
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Reboot after failed erase");
    uint32_t read_val;
    TEST_ASSERT(nkv_get_u32("format_test_key", &read_val) == NKV_OK && read_val == 0xDEADBEEF,
                "First erase failed before changing existing data");
    TEST_ASSERT(nkv_format() == NKV_OK && reinit_nkv() == NKV_OK, "Retry format and reboot");
    TEST_ASSERT(nkv_get_u32("format_test_key", &read_val) == NKV_ERR_NOT_FOUND, "Retry cleared old data");
    print_usage();
}

/* ==================== Group C: GC Correctness (22-27) ==================== */

/* C1: 存活数据填满活动区，备用区不能当作普通追加空间。 */
static void test_gc_no_free_sector(void)
{
    printf("\n=== 18. 活动区空间耗尽测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize before filling the active area");

    char    key[16];
    uint8_t val[NKV_MAX_VALUE_LEN]; /* 先耗尽介质空间，避免先碰到 64 项索引上限。 */
    memset(val, 0xCC, sizeof(val));
    nkv_err_t err = NKV_OK;
    int       count;
    for (count = 0; count < 500; count++)
    {
        snprintf(key, sizeof(key), "fill_%d", count);
        val[0] = (uint8_t) count;
        err    = nkv_set(key, val, sizeof(val));
        if (err != NKV_OK)
        {
            break;
        }
    }
    /* 4 字节对齐下，fill_0 到 fill_99 每条占 16 + 264 B。小索引会先耗尽槽位。 */
    nkv_stats_t stats;
    nkv_get_stats(&stats);
    uint32_t  capacity = stats.live_limit / 280u;
    nkv_err_t expected = NKV_INDEX_SIZE <= capacity ? NKV_ERR_INDEX_FULL : NKV_ERR_NO_SPACE;
    TEST_ASSERT((uint32_t) count == TEST_KEY_LIMIT(capacity) && err == expected,
                "Unique keys stop exactly at the storage or index limit");
    uint32_t before = g_flash_write_count;
    int      i;
    for (i = 0; i < 100; i++)
    {
        snprintf(key, sizeof(key), "fill_%d", count + i);
        if (nkv_set(key, val, sizeof(val)) != expected)
        {
            break;
        }
    }
    TEST_ASSERT(i == 100 && g_flash_write_count == before, "Rejected retries never program Flash");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Reboot with a full active area succeeds");
    uint8_t read_val[sizeof(val)];
    uint8_t len;
    TEST_ASSERT(nkv_get(key, read_val, sizeof(read_val), &len) == NKV_ERR_NOT_FOUND, "Failed key remains absent");
    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "fill_%d", i);
        val[0] = (uint8_t) i;
        if (nkv_get(key, read_val, sizeof(read_val), &len) != NKV_OK || len != sizeof(val) ||
            memcmp(read_val, val, sizeof(val)) != 0)
        {
            break;
        }
    }
    TEST_ASSERT(i == count, "Every acknowledged value survives capacity exhaustion and reboot");
    print_usage();
}

/* C3: 哈希和长度相同的键必须通过完整键名区分。 */
static void test_gc_hash_collision(void)
{
    printf("\n=== 19. GC 哈希冲突测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize for collision test");
    nkv_instance_t* inst = nkv_get_instance();
    nkv_entry_t     first, second;
    uint32_t        addr = inst->write_offset;
    TEST_ASSERT(nkv_set_u32("Aa", 0x11111111) == NKV_OK, "Write first collision key");
    memcpy(&first, &g_flash[addr], sizeof(first));
    addr = inst->write_offset;
    TEST_ASSERT(nkv_set_u32("BB", 0x22222222) == NKV_OK, "Write second collision key");
    memcpy(&second, &g_flash[addr], sizeof(second));
    TEST_ASSERT(first.key_hash == second.key_hash && first.key_len == second.key_len, "Confirm an on-media collision");
    TEST_ASSERT(write_until_gc() == NKV_OK && reinit_nkv() == NKV_OK, "Complete GC and rescan collision keys");
    uint32_t value;
    TEST_ASSERT(nkv_get_u32("Aa", &value) == NKV_OK && value == 0x11111111, "Collision key 1 survives GC");
    TEST_ASSERT(nkv_get_u32("BB", &value) == NKV_OK && value == 0x22222222, "Collision key 2 survives GC");
    print_usage();
}

#if NKV_INCREMENTAL_GC
/* C4: 两次手动 GC 使 Flash 上同时存在回绕前后两代。 */
static void test_gc_incremental_start(void)
{
    printf("\n=== 20. 增量 GC 序号回绕测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize before manual wrap");
    nkv_instance_t* inst = nkv_get_instance();
    inst->sector_seq     = UINT32_MAX - 1;
    TEST_ASSERT(nkv_set_u32("wrap", 0) == NKV_OK, "Create key before manual GC");
    for (uint32_t round = 1; round <= 2; round++)
    {
        TEST_ASSERT(nkv_set_u32("wrap", round) == NKV_OK, "Update key to create garbage");
        for (int i = 0; i < 32 && inst->gc_count < round; i++)
        {
            nkv_gc_step(1);
        }
        TEST_ASSERT(inst->gc_count == round && !nkv_gc_active(), "Manual GC commits before next update");
    }
    uint32_t seq = inst->sector_seq;
    TEST_ASSERT(seq == 0, "Manual GC wraps the 32-bit sequence");
    TEST_ASSERT(reinit_nkv() == NKV_OK && inst->sector_seq == seq, "Reboot selects the newest wrapped sequence");
    uint32_t value;
    TEST_ASSERT(nkv_get_u32("wrap", &value) == NKV_OK && value == 2, "Latest value survives manual sequence wrap");
    print_usage();
}

static uint32_t g_source_data_addr;

static int fail_gc_source_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    if (nkv_gc_active() && addr == g_source_data_addr)
    {
        nkv_get_instance()->flash.read = mock_flash_read;
        return -1;
    }
    return mock_flash_read(addr, buf, len);
}

static void test_gc_lookup_read_failure(int extra_keys)
{
    printf("\n=== GC 读取源记录失败测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize for GC source read failure");
    TEST_ASSERT(nkv_set_u32("x", 42) == NKV_OK, "Write a live key in the GC source");
    g_source_data_addr = nkv_get_instance()->data_offset;
    int i;
    for (i = 0; i < extra_keys; i++)
    {
        char key[16];
        snprintf(key, sizeof(key), "live_%d", i);
        if (nkv_set_u32(key, (uint32_t) i) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(i == extra_keys, "Populate source before GC lookup failure");
    nkv_get_instance()->flash.read = fail_gc_source_read;
    TEST_ASSERT(write_until_gc() == NKV_ERR_FLASH, "Automatic GC reports the Flash read error");
    TEST_ASSERT(nkv_get_instance()->flash.read == mock_flash_read, "GC read failure was injected");
    TEST_ASSERT(nkv_is_sector_valid(0), "Failed GC lookup leaves the source intact");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Reboot after GC lookup failure succeeds");
    uint32_t value = 0;
    TEST_ASSERT(nkv_get_u32("x", &value) == NKV_OK && value == 42, "Key survives a GC lookup read failure");
    print_usage();
}

/* C5: 增量 GC 迁移中途写入失败 */
static void test_gc_migrate_failure(void)
{
    printf("\n=== 21. GC 迁移失败测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize for failed manual GC");
    const int count = TEST_KEY_LIMIT(50);
    char      key[16];
    int       i;
    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "mig_%d", i);
        if (nkv_set_u32(key, (uint32_t) i) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(i == count && nkv_set_u32("mig_0", 50) == NKV_OK, "Create obsolete record for manual GC");
    TEST_ASSERT(nkv_gc_step(1) == 1 && nkv_gc_active(), "Start manual GC");
    uint32_t writes       = g_flash_write_count;
    g_flash_write_fail_at = 2;
    for (i = 0; i < 64 && nkv_gc_active(); i++)
    {
        nkv_gc_step(1);
    }
    TEST_ASSERT(g_flash_write_count == writes + 2 && g_flash_write_fail_at == -1,
                "GC reached the injected write failure");
    flash_fault_reset();
    TEST_ASSERT(!nkv_gc_active() && nkv_get_instance()->gc_count == 0, "GC aborts without committing the target");
    TEST_ASSERT(nkv_get_job_result() == NKV_ERR_FLASH, "Manual GC reports the failed write");

    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "mig_%d", i);
        uint32_t value;
        if (nkv_get_u32(key, &value) != NKV_OK || value != (uint32_t) (i == 0 ? 50 : i))
        {
            break;
        }
    }
    TEST_ASSERT(i == count, "Every current value remains readable after manual GC fails");
    print_usage();
}
#endif

/* C6: 默认配置填满索引，较大配置覆盖 250 个同时存活的键。 */
static void test_gc_stress(void)
{
    printf("\n=== 22. GC 压力测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize before GC stress");
    const int count  = TEST_KEY_LIMIT(250);
    const int writes = (750 + count - 1) / count * count;
    char      key[16];
    int       i;
    for (i = 0; i < writes; i++)
    {
        snprintf(key, sizeof(key), "m%d", i % count);
        if (nkv_set_u32(key, (uint32_t) i) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(i == writes && nkv_get_instance()->gc_count >= 2, "Complete repeated GC at high occupancy");
    TEST_ASSERT(reinit_nkv() == NKV_OK && nkv_get_instance()->index_count == count, "Rebuild all index slots after GC");
    printf("  [INFO] Live keys after GC: %d\n", count);
    for (i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "m%d", i);
        uint32_t value;
        if (nkv_get_u32(key, &value) != NKV_OK || value != (uint32_t) (writes - count + i))
        {
            break;
        }
    }
    TEST_ASSERT(i == count, "All latest values survive GC stress");

    if (count == NKV_INDEX_SIZE)
    {
        uint32_t before = g_flash_write_count;
        TEST_ASSERT(nkv_set_u32("extra", 1) == NKV_ERR_INDEX_FULL && g_flash_write_count == before,
                    "Full index rejects a new key before programming");
        TEST_ASSERT(nkv_set_u32("m0", 42) == NKV_OK, "Existing key can be updated at the limit");
        TEST_ASSERT(nkv_del("m1") == NKV_OK && nkv_get_instance()->index_count == count - 1,
                    "Delete releases one slot");
        TEST_ASSERT(nkv_set_u32("extra", 2) == NKV_OK, "Reuse released slot");
        TEST_ASSERT(reinit_nkv() == NKV_OK && nkv_get_instance()->index_count == count, "Rebuild full index");
        uint32_t value;
        TEST_ASSERT(nkv_get_u32("m0", &value) == NKV_OK && value == 42, "Update at index limit persists");
        TEST_ASSERT(nkv_get_u32("m1", &value) == NKV_ERR_NOT_FOUND, "Deletion at index limit persists");
        TEST_ASSERT(nkv_get_u32("extra", &value) == NKV_OK && value == 2, "Reused index slot persists");

        /* 用户槽用尽后，版本同步仍应能使用专属槽位。 */
        static const uint32_t      factory    = 0;
        static const nkv_default_t defaults[] = {
            {"m0", &factory, sizeof(factory)}
        };
        nkv_set_defaults(defaults, 1);
        TEST_ASSERT(reinit_nkv() == NKV_OK && nkv_get_instance()->has_version &&
                        nkv_get_instance()->index_count == count + 1,
                    "The version slot remains available when user slots are full");
        TEST_ASSERT(nkv_get_u32("m0", &value) == NKV_OK && value == 42, "Version sync keeps the existing value");
        TEST_ASSERT(nkv_set_u32("overflow", 3) == NKV_ERR_INDEX_FULL, "No user slot is added by version sync");
    }
    print_usage();
}

/* ==================== Group D: Cache + Validation (28-30) ==================== */

/* D1: 截断读取在启用和关闭缓存时都要验证实际字节。 */
static void test_truncated_read(void)
{
    printf("\n=== 23. 截断读取测试 ===\n");

    TEST_ASSERT(nkv_format() == NKV_OK, "Reset storage before testing truncated reads");

    uint32_t val = 0xDEADBEEF;
    TEST_ASSERT(nkv_set("trunc_test", &val, sizeof(val)) == NKV_OK, "Write full value");

    uint32_t read_full = 0;
    uint8_t  len       = 0;
    TEST_ASSERT(nkv_get("trunc_test", &read_full, sizeof(read_full), &len) == NKV_OK && len == sizeof(val) &&
                    read_full == val,
                "Full read correct");

#if NKV_CACHE_ENABLE
    /* 让截断读取直接访问 Flash，保留这次读取留下的缓存状态。 */
    nkv_cache_clear();
#endif
    uint8_t read_trunc[2] = {0};
    TEST_ASSERT(nkv_get("trunc_test", read_trunc, sizeof(read_trunc), &len) == NKV_OK && len == sizeof(read_trunc) &&
                    memcmp(read_trunc, &val, sizeof(read_trunc)) == 0,
                "Short buffer receives the first two bytes");
    uint32_t read_after = 0;
    TEST_ASSERT(nkv_get("trunc_test", &read_after, sizeof(read_after), &len) == NKV_OK && len == sizeof(val) &&
                    read_after == val,
                "A full read still returns the original value after a short read");

    print_usage();
}

/* D2: 缓存格式化清除测试 */
#if NKV_CACHE_ENABLE
static void test_cache_format_clears(void)
{
    printf("\n=== 24. 缓存格式化清除测试 ===\n");

    /* 清除缓存 */
    nkv_cache_clear();

    /* 写入键并读取以填充缓存 */
    uint32_t val = 0x11111111;
    TEST_ASSERT(nkv_set_u32("fmt_test", val) == NKV_OK, "Seed cached value");
    uint32_t read_val;
    TEST_ASSERT(nkv_get_u32("fmt_test", &read_val) == NKV_OK && read_val == val, "Read value before format");

    /* 在同名新值覆盖缓存之前检查旧值已经不可见。 */
    TEST_ASSERT(nkv_format() == NKV_OK, "Format while the cache is populated");
    TEST_ASSERT(nkv_get_u32("fmt_test", &read_val) == NKV_ERR_NOT_FOUND, "Format invalidates cached data");
    uint32_t new_val = 0x22222222;
    TEST_ASSERT(nkv_set_u32("fmt_test", new_val) == NKV_OK && nkv_get_u32("fmt_test", &read_val) == NKV_OK &&
                    read_val == new_val,
                "New value returned after format");

    print_usage();
}
#endif

/* D3: 空参数测试 */
static void test_null_params(void)
{
    printf("\n=== 25. 空参数测试 ===\n");

    nkv_err_t err;

    /* nkv_del(NULL) */
    err = nkv_del(NULL);
    TEST_ASSERT(err == NKV_ERR_INVALID, "nkv_del(NULL) returns NKV_ERR_INVALID");

    /* nkv_get(NULL, ...) */
    uint8_t buf[16];
    uint8_t len;
    err = nkv_get(NULL, buf, sizeof(buf), &len);
    TEST_ASSERT(err == NKV_ERR_INVALID, "nkv_get(NULL, ...) returns NKV_ERR_INVALID");

    /* nkv_set(NULL, ...) */
    uint32_t val = 123;
    err          = nkv_set(NULL, &val, sizeof(val));
    TEST_ASSERT(err == NKV_ERR_INVALID, "nkv_set(NULL, ...) returns NKV_ERR_INVALID");

    print_usage();
}

/* ==================== Group E: Boundary (26-27) ==================== */

/* E1: 最大键值大小测试 */
static void test_max_key_value_size(void)
{
    printf("\n=== 26. 最大键值大小测试 ===\n");

    TEST_ASSERT(nkv_format() == NKV_OK, "Clear full index before maximum-size key test");
    /* 最大有效键长度: NKV_MAX_KEY_LEN - 1 */
    char      max_key[NKV_MAX_KEY_LEN];
    uint8_t   max_val[NKV_MAX_VALUE_LEN];
    uint8_t   read_val[NKV_MAX_VALUE_LEN];
    uint8_t   len;
    nkv_err_t err;

    /* 构造最大有效键 */
    memset(max_key, 'k', NKV_MAX_KEY_LEN - 1);
    max_key[NKV_MAX_KEY_LEN - 1] = '\0';

    /* 构造最大值 */
    for (int i = 0; i < NKV_MAX_VALUE_LEN; i++)
        max_val[i] = (uint8_t) i;

    /* 写入最大键值 */
    err = nkv_set(max_key, max_val, NKV_MAX_VALUE_LEN);
    TEST_ASSERT(err == NKV_OK, "nkv_set with max key and max value");

    /* 读取并验证 */
    err = nkv_get(max_key, read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && len == NKV_MAX_VALUE_LEN, "nkv_get with max key returns correct len");

    uint8_t val_match = 1;
    for (int i = 0; i < NKV_MAX_VALUE_LEN; i++)
    {
        if (read_val[i] != (uint8_t) i)
        {
            val_match = 0;
            break;
        }
    }
    TEST_ASSERT(val_match == 1, "Max value data matches");

    /* 测试超出最大键长度 */
    char long_key[NKV_MAX_KEY_LEN + 2];
    memset(long_key, 'x', NKV_MAX_KEY_LEN);
    long_key[NKV_MAX_KEY_LEN]     = 'y';
    long_key[NKV_MAX_KEY_LEN + 1] = '\0';

    err = nkv_set(long_key, max_val, 4);
    TEST_ASSERT(err == NKV_ERR_INVALID, "nkv_set with key >= NKV_MAX_KEY_LEN returns NKV_ERR_INVALID");

    err = nkv_set("", max_val, 4);
    TEST_ASSERT(err == NKV_ERR_INVALID, "nkv_set with empty key returns NKV_ERR_INVALID");

    char huge_key[300];
    memset(huge_key, 'z', sizeof(huge_key) - 1);
    huge_key[sizeof(huge_key) - 1] = '\0';
    err                            = nkv_set(huge_key, max_val, 4);
    TEST_ASSERT(err == NKV_ERR_INVALID, "nkv_set with key > 255 returns NKV_ERR_INVALID");

    print_usage();
}

/* E2: 序号回绕测试 */
static void test_sequence_wraparound(void)
{
    printf("\n=== 27. 序号回绕测试 ===\n");

    /* 重新初始化 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "Initialize and scan simulated Flash");

    nkv_instance_t* inst = nkv_get_instance();

    /* 先把 UINT32_MAX 持久化，再跨过边界，检查双区同时有效时的选区。 */
    inst->sector_seq = UINT32_MAX - 1;
    TEST_ASSERT(nkv_set_u32("wrap", 11) == NKV_OK && write_until_gc() == NKV_OK, "Commit pre-wrap generation");
    TEST_ASSERT(nkv_set_u32("wrap", 22) == NKV_OK && write_until_gc() == NKV_OK, "Commit post-wrap generation");
    uint32_t seq           = inst->sector_seq;
    uint8_t  active_sector = inst->active_sector;
    TEST_ASSERT(seq == 0, "Automatic GC wraps the 32-bit sequence");
    TEST_ASSERT(reinit_nkv() == NKV_OK && inst->sector_seq == seq && inst->active_sector == active_sector,
                "Scan selects the newer generation across wrap");
    uint32_t value;
    TEST_ASSERT(nkv_get_u32("wrap", &value) == NKV_OK && value == 22, "Post-wrap value survives reboot");

    print_usage();
}

/* ==================== Group F: Batch + Namespace (28-29) ==================== */

#if NKV_NS_ENABLE
/* 命名空间遍历回调 */
static uint8_t test_ns_foreach_cb(const char* key, const void* value, uint8_t val_len, void* ctx)
{
    (void) key;
    (void) value;
    (void) val_len;
    uint8_t* cnt = (uint8_t*) ctx;
    (*cnt)++;
    return 0;
}
#endif

/* 28. 批量操作测试 */
static void test_batch_ops(void)
{
    printf("\n=== 28. 批量操作测试 ===\n");

    /* 格式化重新开始 */
    TEST_ASSERT(nkv_format() == NKV_OK, "Format test storage");

    /* 批量写入 */
    nkv_batch_item_t items[5] = {
        {.key = "batch_a", .value = &(uint32_t) {100}, .len = 4},
        {.key = "batch_b", .value = &(uint32_t) {200}, .len = 4},
        {.key = "batch_c", .value = &(uint32_t) {300}, .len = 4},
        {.key = "batch_d", .value = &(uint32_t) {400}, .len = 4},
        {.key = "batch_e", .value = &(uint32_t) {500}, .len = 4},
    };

    nkv_err_t err = nkv_set_multi(items, 5);
    TEST_ASSERT(err == NKV_OK, "nkv_set_multi(5 items)");

    /* 验证写入 */
    uint32_t val;
    uint8_t  len;
    err = nkv_get("batch_a", &val, sizeof(val), &len);
    TEST_ASSERT(err == NKV_OK && val == 100, "batch_a == 100");
    err = nkv_get("batch_c", &val, sizeof(val), &len);
    TEST_ASSERT(err == NKV_OK && val == 300, "batch_c == 300");
    err = nkv_get("batch_e", &val, sizeof(val), &len);
    TEST_ASSERT(err == NKV_OK && val == 500, "batch_e == 500");

    /* 批量更新 */
    nkv_batch_item_t updates[3] = {
        {.key = "batch_a", .value = &(uint32_t) {110}, .len = 4},
        {.key = "batch_b", .value = &(uint32_t) {220}, .len = 4},
        {.key = "batch_c", .value = &(uint32_t) {330}, .len = 4},
    };

    err = nkv_set_multi(updates, 3);
    TEST_ASSERT(err == NKV_OK, "nkv_set_multi(update 3 items)");

    err = nkv_get("batch_a", &val, sizeof(val), &len);
    TEST_ASSERT(err == NKV_OK && val == 110, "batch_a updated to 110");

    /* 缺失键和空键都应跳过，剩下三项按请求顺序紧凑输出。每轮使用干净的缓冲区。 */
    const char* skipped[] = {"batch_x", ""};
    for (uint8_t k = 0; k < 2; k++)
    {
        const char*      keys[]         = {"batch_a", "batch_b", skipped[k], "batch_c"};
        uint8_t          buffers[4][16] = {0};
        nkv_batch_item_t out_items[4]   = {0};
        uint8_t          out_count      = 0;
        for (uint8_t i = 0; i < 4; i++)
        {
            out_items[i].value = buffers[i];
            out_items[i].len   = sizeof(buffers[i]);
        }
        err = nkv_get_multi(keys, 4, out_items, &out_count);
        TEST_ASSERT(err == NKV_OK && out_count == 3, "Multi-read skips only the missing or empty key");
        for (uint8_t i = 0; i < 3; i++)
        {
            TEST_ASSERT(out_items[i].key && strcmp(out_items[i].key, updates[i].key) == 0 &&
                            out_items[i].len == updates[i].len &&
                            memcmp(buffers[i], updates[i].value, updates[i].len) == 0,
                        updates[i].key);
        }
    }

    print_usage();
}

#if NKV_NS_ENABLE
/* 29. 命名空间测试 */
static void test_namespace(void)
{
    printf("\n=== 29. 命名空间测试 ===\n");

    /* 格式化重新开始 */
    TEST_ASSERT(nkv_format() == NKV_OK, "Format test storage");

    /* 在不同命名空间写入相同 key */
    uint32_t  wifi_val = 1;
    uint32_t  bt_val   = 2;
    nkv_err_t err;

    err = nkv_set_ns("wifi", "enabled", &wifi_val, sizeof(wifi_val));
    TEST_ASSERT(err == NKV_OK, "nkv_set_ns(wifi:enabled)");

    err = nkv_set_ns("bt", "enabled", &bt_val, sizeof(bt_val));
    TEST_ASSERT(err == NKV_OK, "nkv_set_ns(bt:enabled)");

    /* 验证隔离 */
    uint32_t read_val;
    uint8_t  len;

    err = nkv_get_ns("wifi", "enabled", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == 1, "wifi:enabled == 1");

    err = nkv_get_ns("bt", "enabled", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == 2, "bt:enabled == 2");

    /* 测试存在性检查 */
    TEST_ASSERT(nkv_exists_ns("wifi", "enabled") == 1, "nkv_exists_ns(wifi:enabled) == 1");
    TEST_ASSERT(nkv_exists_ns("wifi", "missing") == 0, "nkv_exists_ns(wifi:missing) == 0");

    /* 测试命名空间遍历 */
    uint8_t count = 0;
    err           = nkv_foreach_ns("wifi", test_ns_foreach_cb, &count);
    TEST_ASSERT(err == NKV_OK && count == 1, "nkv_foreach_ns(wifi) found 1 item");

    /* 测试删除单个 key */
    err = nkv_del_ns("wifi", "enabled");
    TEST_ASSERT(err == NKV_OK, "nkv_del_ns(wifi:enabled)");
    TEST_ASSERT(nkv_exists_ns("wifi", "enabled") == 0, "wifi:enabled deleted");

    /* 测试批量删除命名空间 */
    TEST_ASSERT(nkv_set_ns("motor", "speed", &(uint32_t) {1000}, 4) == NKV_OK, "Set motor speed");
    TEST_ASSERT(nkv_set_ns("motor", "accel", &(uint32_t) {500}, 4) == NKV_OK, "Set motor acceleration");
    TEST_ASSERT(nkv_exists_ns("motor", "speed") == 1, "motor:speed exists");
    TEST_ASSERT(nkv_exists_ns("motor", "accel") == 1, "motor:accel exists");

    err = nkv_del_ns_all("motor");
    TEST_ASSERT(err == NKV_OK, "nkv_del_ns_all(motor)");
    TEST_ASSERT(nkv_exists_ns("motor", "speed") == 0, "motor:speed deleted");
    TEST_ASSERT(nkv_exists_ns("motor", "accel") == 0, "motor:accel deleted");

    print_usage();
}
#endif

/* ==================== 主函数 ==================== */

int main(void)
{
    console_init();
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IOLBF, 1024);

    printf("========================================\n");
    printf("   NanoKV 完整功能测试\n");
    printf("========================================\n");

    /* 初始化计时器 */
    timer_init();

    /* 初始化模拟 Flash */
    memset(g_flash, 0xFF, sizeof(g_flash));
    g_flash_write_count = 0;
    g_flash_erase_count = 0;
    flash_fault_reset();

    nkv_flash_ops_t ops;
    build_flash_ops(&ops);

    /* 初始化 NanoKV */
    nkv_err_t err = nkv_internal_init(&ops);
    printf("\nnkv_internal_init -> %d\n", err);
    if (err != NKV_OK)
        return -1;

    err = nkv_scan();
    printf("nkv_scan -> %d\n", err);
    if (err != NKV_OK)
        return -1;

    print_usage();

    /* ==================== 现有测试 (1-11) ==================== */
    test_kv_basic();
    test_kv_defaults();

#if NKV_CACHE_ENABLE
    test_cache();
#endif

    test_alignment();
    test_full_gc();

#if NKV_INCREMENTAL_GC
    test_incremental_gc_detail();
#endif

    test_multi_keys();
    test_performance_benchmark();

#if NKV_INCREMENTAL_GC
    test_incremental_gc_full();
#endif

    test_version_sync();
    test_power_fail_safety();

    /* ==================== Group A: Flash Physical (12-14) ==================== */
    test_flash_write_1to0();
    test_flash_no_bit_flip();
    test_flash_erase_counting();

    /* ==================== Group B: Power-fail Safety (15-17) ==================== */
    test_powerfail_kv_set();
    test_update_cleanup_failure_gc_keeps_new_value();
    test_default_lookup_read_failure();
    test_scan_read_failure();
    test_powerfail_gc();
    test_powerfail_format();

    /* ==================== Group C: GC Correctness (18-22) ==================== */
    test_gc_no_free_sector();
    test_gc_hash_collision();

#if NKV_INCREMENTAL_GC
    test_gc_incremental_start();
    test_gc_migrate_failure();
    test_gc_lookup_read_failure(0);
    test_gc_lookup_read_failure(TEST_KEY_LIMIT(102) - 2);
#endif

    test_gc_stress();

    /* ==================== Group D: Cache + Validation (23-25) ==================== */
    test_truncated_read();
#if NKV_CACHE_ENABLE
    test_cache_format_clears();
#endif

    test_null_params();

    /* ==================== Group E: Boundary (26-27) ==================== */
    test_max_key_value_size();
    test_sequence_wraparound();

    /* ==================== Group F: Batch + Namespace (28-29) ==================== */
    test_batch_ops();
#if NKV_NS_ENABLE
    test_namespace();
#endif

    /* 打印性能统计 */
    print_perf_summary();

    /* 打印测试结果 */
    printf("\n========================================\n");
    printf("   测试结果: PASS=%u, FAIL=%u\n", g_test_pass, g_test_fail);
    printf("========================================\n");

    return (g_test_fail > 0) ? -1 : 0;
}
