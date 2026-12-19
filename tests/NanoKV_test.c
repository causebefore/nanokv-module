/**
 * @file NanoKV_test.c
 * @brief NanoKV 功能与 Flash 故障恢复测试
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

static uint8_t  g_flash[TEST_FLASH_SIZE];
static uint8_t  g_flash_snapshot[TEST_FLASH_SIZE];
static uint32_t g_test_pass           = 0;
static uint32_t g_test_fail           = 0;
static uint32_t g_flash_write_count   = 0;
static uint32_t g_flash_erase_count   = 0;
static int32_t  g_flash_read_fail_at  = -1;
static int32_t  g_flash_write_fail_at = -1;
static int32_t  g_flash_erase_fail_at = -1;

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

#define PERF_ADD(field, val)                                                                                           \
    do                                                                                                                 \
    {                                                                                                                  \
        g_perf.field##_time_us += (val);                                                                               \
        g_perf.field##_count++;                                                                                        \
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
    g_flash_read_fail_at  = -1;
    g_flash_write_fail_at = -1;
    g_flash_erase_fail_at = -1;
}

static int mock_flash_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    if (flash_range_check(addr, len) != 0)
        return -1;
    if (g_flash_read_fail_at > 0 && --g_flash_read_fail_at == 0)
    {
        return -1;
    }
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
    TEST_ASSERT(nkv_find_default("brightness") == defaults, "defaults registered");

    /* 未写入时，使用 get_default 获取默认值 */
    uint32_t  brightness = 0;
    uint8_t   len;
    nkv_err_t err = nkv_get_default("brightness", &brightness, sizeof(brightness), &len);
    TEST_ASSERT(err == NKV_OK && brightness == 100, "nkv_get_default(brightness) == 100");

    /* 写入新值后，get_default 应返回新值 */
    brightness = 50;
    nkv_set("brightness", &brightness, sizeof(brightness));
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
    nkv_set("cached_key", &data, sizeof(data));

    uint32_t read_data;
    uint8_t  len;
    for (int i = 0; i < 10; i++)
    {
        nkv_get("cached_key", &read_data, sizeof(read_data), &len);
    }

    /* 获取缓存统计 */
    nkv_cache_stats_t stats;
    nkv_cache_stats(&stats);
    printf("  [INFO] Cache: hits=%u, misses=%u, hit_rate=%.1f%%\n",
           (unsigned) stats.hit_count,
           (unsigned) stats.miss_count,
           stats.hit_rate);

    TEST_ASSERT(stats.hit_count > 0, "Cache hit count > 0");

    /* 清除缓存 */
    nkv_cache_clear();
    nkv_cache_stats(&stats);
    TEST_ASSERT(stats.hit_count == 0 && stats.miss_count == 0, "nkv_cache_clear resets counters");

    print_usage();
}
#endif

/* 4. 对齐验证测试 */
static void test_alignment(void)
{
    printf("\n=== 4. 对齐验证测试 ===\n");

    nkv_instance_t* inst  = nkv_get_instance();
    uint32_t        align = inst->flash.align;

    /* 记录初始偏移 */
    uint32_t start_offset = inst->write_offset;
    TEST_ASSERT((start_offset % align) == 0, "Initial offset is aligned");

    /* 写入不同长度的数据，验证对齐 */
    uint8_t data1 = 0xAA;                  /* 1 字节值 */
    nkv_set("al1", &data1, sizeof(data1)); /* header(4) + key(3) + val(1) + crc(2) = 10 -> 12 */
    TEST_ASSERT((inst->write_offset % align) == 0, "Offset aligned after 1-byte value");
    printf("  [INFO] After al1: offset=%u (align=%u)\n", (unsigned) inst->write_offset, (unsigned) align);

    uint16_t data2 = 0xBBCC;               /* 2 字节值 */
    nkv_set("al2", &data2, sizeof(data2)); /* header(4) + key(3) + val(2) + crc(2) = 11 -> 12 */
    TEST_ASSERT((inst->write_offset % align) == 0, "Offset aligned after 2-byte value");
    printf("  [INFO] After al2: offset=%u\n", (unsigned) inst->write_offset);

    uint8_t data3[5] = {1, 2, 3, 4, 5};   /* 5 字节值 */
    nkv_set("al3", data3, sizeof(data3)); /* header(4) + key(3) + val(5) + crc(2) = 14 -> 16 */
    TEST_ASSERT((inst->write_offset % align) == 0, "Offset aligned after 5-byte value");
    printf("  [INFO] After al3: offset=%u\n", (unsigned) inst->write_offset);

    uint8_t data4[7] = {0};               /* 7 字节值 */
    nkv_set("al4", data4, sizeof(data4)); /* header(4) + key(3) + val(7) + crc(2) = 16 -> 16 */
    TEST_ASSERT((inst->write_offset % align) == 0, "Offset aligned after 7-byte value");
    printf("  [INFO] After al4: offset=%u\n", (unsigned) inst->write_offset);

    print_usage();
}

/* 5. 验证回收后可以复用空间，不能只判断扇区序号是否变化。 */
static void test_full_gc(void)
{
    printf("\n=== 5. GC 空间复用测试 ===\n");

    TEST_ASSERT(nkv_format() == NKV_OK, "format before GC");
    TEST_ASSERT(nkv_set_u32("keep", 42) == NKV_OK, "keep a live record in the oldest sector");

    /* 写入量超过两倍物理容量，任一轮失败都不能用缓存命中掩盖。 */
    uint8_t  data[128] = {0};
    uint32_t seq;
    for (seq = 1; seq <= 256; seq++)
    {
        memcpy(data, &seq, sizeof(seq));
        if (nkv_set("hot", data, sizeof(data)) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(seq == 257, "all 256 updates should fit after recycling");
    TEST_ASSERT(nkv_get_instance()->gc_count > 0, "at least one sector was reclaimed");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "reboot after GC");
    uint32_t value = 0;
    TEST_ASSERT(nkv_get_u32("keep", &value) == NKV_OK && value == 42, "cold key survives GC");
    TEST_ASSERT(nkv_get("hot", data, sizeof(data), NULL) == NKV_OK, "read latest value from Flash");
    memcpy(&value, data, sizeof(value));
    TEST_ASSERT(value == 256, "recovered last committed update");
    print_usage();
}

/* 6. 增量 GC 详细测试 */
#if NKV_INCREMENTAL_GC
static void test_incremental_gc_detail(void)
{
    printf("\n=== 6. 增量 GC 详细测试 ===\n");

    nkv_instance_t* inst = nkv_get_instance();

    /* 格式化重新开始 */
    nkv_format();
    uint8_t initial_sector = inst->active_sector;

    printf("  [INFO] Start: sector=%u, seq=%u, offset=%u\n",
           inst->active_sector,
           inst->sector_seq,
           (unsigned) inst->write_offset);

    /* 写入数据填满当前扇区，触发增量 GC */
    char    key[16];
    uint8_t val[48];
    int     write_count = 0;
    memset(val, 0xAA, sizeof(val));

    for (int i = 0; i < 100; i++)
    {
        snprintf(key, sizeof(key), "igc%d", i);
        nkv_err_t err = nkv_set(key, val, sizeof(val));
        if (err != NKV_OK)
        {
            printf("  [INFO] Write stopped at i=%d, err=%d\n", i, err);
            break;
        }
        write_count++;

        /* 每隔 20 次检查 GC 状态 */
        if ((i + 1) % 20 == 0)
        {
            printf("  [INFO] i=%d: sector=%u, offset=%u, gc_active=%u\n",
                   i,
                   inst->active_sector,
                   (unsigned) inst->write_offset,
                   nkv_gc_active());
        }
    }

    printf("  [INFO] Total writes: %d\n", write_count);

    /* 增量 GC 现象：
     * 1. gc_active 在扇区用完时变为 1
     * 2. 每次 nkv_set 后自动迁移 NKV_GC_ENTRIES_PER_WRITE 个条目
     * 3. 旧扇区扫描完后自动擦除，gc_active 变为 0
     */
    TEST_ASSERT(inst->active_sector != initial_sector || inst->sector_seq > 1, "Sector switched or sequence increased");

    /* 验证数据完整性 */
    uint8_t read_val[48];
    uint8_t len;
    int     valid = 0;
    for (int i = 0; i < write_count; i += 5)
    {
        snprintf(key, sizeof(key), "igc%d", i);
        if (nkv_get(key, read_val, sizeof(read_val), &len) == NKV_OK)
            valid++;
    }
    TEST_ASSERT(valid > 0, "Data accessible after incremental GC");
    printf("  [INFO] Verified %d entries\n", valid);

    print_usage();
}
#endif

/* 7. 多键写入与读取测试 */
static void test_multi_keys(void)
{
    printf("\n=== 7. 多键写入与读取测试 ===\n");

    /* 写入多个不同类型的键 */
    uint8_t  u8_val    = 255;
    uint16_t u16_val   = 65535;
    uint32_t u32_val   = 0xDEADBEEF;
    char     str_val[] = "Hello";

    nkv_set("u8_key", &u8_val, sizeof(u8_val));
    nkv_set("u16_key", &u16_val, sizeof(u16_val));
    nkv_set("u32_key", &u32_val, sizeof(u32_val));
    nkv_set("str_key", str_val, sizeof(str_val));

    /* 读取并验证 */
    uint8_t  r_u8;
    uint16_t r_u16;
    uint32_t r_u32;
    char     r_str[16];
    uint8_t  len;

    nkv_get("u8_key", &r_u8, sizeof(r_u8), &len);
    TEST_ASSERT(r_u8 == 255, "u8_key == 255");

    nkv_get("u16_key", &r_u16, sizeof(r_u16), &len);
    TEST_ASSERT(r_u16 == 65535, "u16_key == 65535");

    nkv_get("u32_key", &r_u32, sizeof(r_u32), &len);
    TEST_ASSERT(r_u32 == 0xDEADBEEF, "u32_key == 0xDEADBEEF");

    nkv_get("str_key", r_str, sizeof(r_str), &len);
    TEST_ASSERT(strcmp(r_str, "Hello") == 0, "str_key == 'Hello'");

    print_usage();
}

/* 8. 性能基准测试 */
static void test_performance_benchmark(void)
{
    printf("\n=== 8. 性能基准测试 ===\n");

    nkv_format();

    char     key[16];
    uint32_t val;
    uint8_t  len;
    double   elapsed;
    int      count = 100;

    /* SET 性能测试 */
    timer_start();
    for (int i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "perf%d", i);
        val = i * 1000;
        nkv_set(key, &val, sizeof(val));
    }
    elapsed = timer_elapsed_us();
    printf("  [PERF] SET %d entries: %.1fus total, %.2fus/op\n", count, elapsed, elapsed / count);
    PERF_ADD(set, elapsed);

    /* GET 性能测试 */
    timer_start();
    for (int i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "perf%d", i);
        nkv_get(key, &val, sizeof(val), &len);
    }
    elapsed = timer_elapsed_us();
    printf("  [PERF] GET %d entries: %.1fus total, %.2fus/op\n", count, elapsed, elapsed / count);
    PERF_ADD(get, elapsed);

    /* DEL 性能测试 */
    timer_start();
    for (int i = 0; i < count; i++)
    {
        snprintf(key, sizeof(key), "perf%d", i);
        nkv_del(key);
    }
    elapsed = timer_elapsed_us();
    printf("  [PERF] DEL %d entries: %.1fus total, %.2fus/op\n", count, elapsed, elapsed / count);
    PERF_ADD(del, elapsed);


    print_usage();
}

/* 9. 填满 3 扇区的增量 GC 测试 */
#if NKV_INCREMENTAL_GC
static void test_incremental_gc_full(void)
{
    printf("\n=== 9. 填满 3 扇区增量 GC 测试 ===\n");
    fflush(stdout);

    memset(g_flash, 0xFF, sizeof(g_flash));
    g_flash_write_count = 0;
    g_flash_erase_count = 0;
    flash_fault_reset();

    nkv_format();

    nkv_instance_t* inst = nkv_get_instance();
    printf("  [INFO] sector_size=%u, sector_count=%u\n", (unsigned) inst->flash.sector_size, inst->flash.sector_count);
    fflush(stdout);

    char    key[16];
    uint8_t val[32];
    int     write_count    = 0;
    int     gc_trigger_cnt = 0;
    uint8_t last_gc_state  = 0;

    memset(val, 0xBB, sizeof(val));

    /* 反复覆盖写同一批键，产生大量废弃条目以触发增量 GC */
    for (int round = 0; round < 30; round++)
    {
        for (int i = 0; i < 20; i++)
        {
            snprintf(key, sizeof(key), "gc3_%d", i);
            val[0] = (uint8_t) round;

            nkv_err_t err = nkv_set(key, val, sizeof(val));
            if (err != NKV_OK)
            {
                printf("  [INFO] Write stopped at round=%d i=%d, err=%d\n", round, i, err);
                goto done;
            }
            write_count++;

            uint8_t cur_gc = nkv_gc_active();
            if (cur_gc && !last_gc_state)
            {
                gc_trigger_cnt++;
                printf("  [INFO] GC triggered at write=%d, sector=%u\n", write_count, inst->active_sector);
            }
            last_gc_state = cur_gc;
        }
    }

done:
    printf("  [INFO] Total writes: %d, GC triggers: %d\n", write_count, gc_trigger_cnt);

    uint8_t read_val[32];
    uint8_t len;
    int     valid = 0;
    for (int i = 0; i < 20; i++)
    {
        snprintf(key, sizeof(key), "gc3_%d", i);
        if (nkv_get(key, read_val, sizeof(read_val), &len) == NKV_OK && len == 32)
            valid++;
    }
    TEST_ASSERT(valid == 20, "Data integrity after 3-sector GC");
    printf("  [INFO] Verified %d/20 entries\n", valid);

    TEST_ASSERT(gc_trigger_cnt >= 1 || inst->sector_seq > 3, "GC should have triggered");

    print_usage();
}
#endif

/* 10. 配置版本自动同步测试 */
static void test_version_sync(void)
{
    printf("\n=== 10. 配置版本自动同步测试 ===\n");

    /* 重新初始化，模拟新版本启动 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    reinit_nkv();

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

    /* 修改值后重新同步，不应覆盖已有值。 */
    uint32_t new_vol = 100;
    TEST_ASSERT(nkv_set("sync_vol", &new_vol, sizeof(new_vol)) == NKV_OK, "update default");

    /* 再次设置默认值（版本未变，不应重新同步） */
    nkv_set_defaults(defaults, 2);

    read_vol = 0;
    TEST_ASSERT(nkv_get("sync_vol", &read_vol, sizeof(read_vol), &len) == NKV_OK, "read updated value");
    TEST_ASSERT(read_vol == 100, "sync_vol preserved after re-sync (100)");


    print_usage();
}

/* 11. 掉电安全测试 (原始版本保留) */
static void test_power_fail_safety(void)
{
    printf("\n=== 11. 掉电安全测试 ===\n");

    /* 重新初始化 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    reinit_nkv();

    /* 写入一个值 */
    uint32_t original = 12345;
    nkv_set("pf_key", &original, sizeof(original));

    printf("  [INFO] Simulating power failure during write...\n");

    /* 模拟写入过程中掉电：手动写入一个 WRITING 状态的条目 */
    nkv_instance_t* inst       = nkv_get_instance();
    uint32_t        write_addr = inst->flash.base + inst->active_sector * inst->flash.sector_size + inst->write_offset;
    uint8_t         dirty_entry[32];
    nkv_err_t       err;

    memset(dirty_entry, 0xFF, sizeof(dirty_entry));
    /* state = WRITING (0xFFFE), key_len = 6, val_len = 4 */
    dirty_entry[0] = 0xFE;
    dirty_entry[1] = 0xFF; /* WRITING state */
    dirty_entry[2] = 6;    /* key_len */
    dirty_entry[3] = 4;    /* val_len */
    memcpy(&dirty_entry[4], "dirty!", 6);
    uint32_t dirty_val = 99999;
    memcpy(&dirty_entry[10], &dirty_val, 4);
    /* CRC 先不写，模拟不完整写入 */

    /* 直接写入 Flash */
    mock_flash_write(write_addr, dirty_entry, 16);
    inst->write_offset += 16; /* 更新偏移 */

    printf("  [INFO] Dirty entry written at offset %u\n", (unsigned) write_addr);

    /* 模拟重启：重新扫描 */
    printf("  [INFO] Simulating reboot (nkv_scan)...\n");
    reinit_nkv();

    /* 验证原始数据仍然可读 */
    uint32_t read_val = 0;
    uint8_t  len;
    err = nkv_get("pf_key", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == 12345, "Original data preserved after power fail");

    /* 验证脏数据不可读（应该被清理或跳过） */
    err = nkv_get("dirty!", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err != NKV_OK, "Dirty entry not readable (cleaned or skipped)");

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

static int fail_first_key_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    /* 只在同步默认值比对第一个键名时失败，后续 Flash 读恢复正常。 */
    if (addr == NKV_SECTOR_HDR_SIZE + NKV_HEADER_SIZE)
    {
        nkv_get_instance()->flash.read = mock_flash_read;
        return -1;
    }
    return mock_flash_read(addr, buf, len);
}

/* 同步默认值时读取失败，不应把已有配置当作缺失，也不能写入新版本号。 */
static void test_default_lookup_read_failure(void)
{
    memset(g_flash, 0xFF, sizeof(g_flash));
    reinit_nkv();
    TEST_ASSERT(nkv_set_u32("x", 99) == NKV_OK, "save user value before syncing defaults");
    const uint32_t      factory    = 25;
    const nkv_default_t defaults[] = {
        {"x", &factory, sizeof(factory)}
    };
    uint32_t writes                = g_flash_write_count;
    nkv_get_instance()->flash.read = fail_first_key_read;
    nkv_set_defaults(defaults, 1);
    TEST_ASSERT(nkv_get_instance()->flash.read == mock_flash_read && g_flash_write_count == writes,
                "failed lookup leaves user value and version untouched");
    reinit_nkv();
    uint32_t value;
    TEST_ASSERT(nkv_get_u32("x", &value) == NKV_OK && value == 99, "default does not replace user value");
}

static void test_scan_read_failure(void)
{
    printf("\n=== 启动扫描读取失败测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    g_flash_read_fail_at = TEST_SECTOR_COUNT + 1; /* 首次格式化前探测空白扇区 */
    uint32_t writes      = g_flash_write_count;
    uint32_t erases      = g_flash_erase_count;
    TEST_ASSERT(reinit_nkv() == NKV_ERR_FLASH, "blank check reports a read failure");
    TEST_ASSERT(g_flash_write_count == writes && g_flash_erase_count == erases,
                "failed blank check leaves flash untouched");

    flash_fault_reset();
    TEST_ASSERT(reinit_nkv() == NKV_OK, "initialize flash after a failed blank check");
    TEST_ASSERT(nkv_set_u32("volume", 50) == NKV_OK, "write a value before reboot");
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.read = fail_first_key_read;
    TEST_ASSERT(nkv_internal_init(&ops) == NKV_OK, "initialize before synchronizing defaults");
    const nkv_default_t defaults[] = {NKV_DEF_INT("volume", 99)};
    nkv_set_defaults(defaults, NKV_DEFAULT_SIZE(defaults));
    TEST_ASSERT(nkv_scan() == NKV_ERR_FLASH, "default synchronization reports a failed lookup");
    TEST_ASSERT(nkv_scan() == NKV_OK, "retry default synchronization after a read failure");
    uint32_t volume = 0;
    TEST_ASSERT(nkv_get_u32("volume", &volume) == NKV_OK && volume == 50, "default does not overwrite a stored value");
    flash_snapshot_save();

    /* 逐次注入一次读故障，覆盖扇区头、条目、写入尾部探测和版本读取。 */
    for (int32_t fail_at = 1;; fail_at++)
    {
        flash_snapshot_restore();
        writes               = g_flash_write_count;
        erases               = g_flash_erase_count;
        g_flash_read_fail_at = fail_at;
        nkv_err_t err        = reinit_nkv();
        if (g_flash_read_fail_at > 0)
        {
            flash_fault_reset();
            TEST_ASSERT(err == NKV_OK, "reboot succeeds when all reads succeed");
            break;
        }

        TEST_ASSERT(err == NKV_ERR_FLASH && !nkv_get_instance()->initialized, "a failed scan leaves storage offline");
        TEST_ASSERT(g_flash_write_count == writes && g_flash_erase_count == erases,
                    "a failed scan never erases or writes");
        TEST_ASSERT(memcmp(g_flash, g_flash_snapshot, sizeof(g_flash)) == 0, "failed scan preserves Flash");
        TEST_ASSERT(nkv_scan() == NKV_OK, "retry scan after a transient read failure");
        uint32_t value = 0;
        TEST_ASSERT(nkv_get_u32("volume", &value) == NKV_OK && value == 50, "retry recovers the original value");
    }
    print_usage();
}

static void test_scan_unknown_partition(void)
{
    printf("\n=== 未识别的非空分区保护测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    g_flash[TEST_FLASH_SIZE - 1] = 0x12; /* 扇区头均为空，但分区尾部已有数据 */
    uint32_t writes              = g_flash_write_count;
    uint32_t erases              = g_flash_erase_count;
    TEST_ASSERT(reinit_nkv() == NKV_ERR_INVALID, "reject a nonempty partition without a KV header");
    TEST_ASSERT(!nkv_get_instance()->initialized, "unrecognized storage stays offline");
    TEST_ASSERT(g_flash_write_count == writes && g_flash_erase_count == erases && g_flash[TEST_FLASH_SIZE - 1] == 0x12,
                "scan preserves unrecognized data");
    TEST_ASSERT(nkv_format() == NKV_OK && g_flash[TEST_FLASH_SIZE - 1] == 0xFF, "explicit format clears the partition");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "explicitly formatted storage is usable after reboot");
    print_usage();
}

/* B1: KV 写入掉电安全测试 */
static void test_powerfail_kv_set(void)
{
    printf("\n=== 15. KV 写入掉电安全测试 ===\n");

    /* 第一次写 WRITING，第二次提交 VALID，第三次清理旧值。直接从故障现场重启。 */
    for (int32_t fail_at = 1; fail_at <= 3; fail_at++)
    {
        memset(g_flash, 0xFF, sizeof(g_flash));
        TEST_ASSERT(reinit_nkv() == NKV_OK, "initialize before power failure");
        TEST_ASSERT(nkv_set_u32("pf_key", 12345) == NKV_OK, "write initial value");
        g_flash_write_fail_at = fail_at;
        TEST_ASSERT(nkv_set_u32("pf_key", 99999) == NKV_ERR_FLASH, "update reports the injected failure");
        flash_fault_reset();
        TEST_ASSERT(reinit_nkv() == NKV_OK, "restart without rolling back Flash");
        uint32_t expected = fail_at == 3 ? 99999 : 12345;
        uint32_t actual   = 0;
        TEST_ASSERT(nkv_get_u32("pf_key", &actual) == NKV_OK && actual == expected, "last committed value survives");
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
    reinit_nkv();

    uint32_t old_val = 1111;
    uint32_t new_val = 2222;
    uint32_t read_val;
    uint8_t  len;

    nkv_err_t err = nkv_set("upd_pf", &old_val, sizeof(old_val));
    TEST_ASSERT(err == NKV_OK, "initial value write succeeds");

    /* update path writes: new entry, VALID state, old-entry cleanup. Fail the cleanup write. */
    g_flash_write_fail_at = 3;
    err                   = nkv_set("upd_pf", &new_val, sizeof(new_val));
    TEST_ASSERT(err == NKV_ERR_FLASH, "cleanup failure is reported");
    flash_fault_reset();

    err = nkv_get("upd_pf", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == new_val, "new value is visible after cleanup failure");

    TEST_ASSERT(nkv_set_u32("del_pf", old_val) == NKV_OK, "initial value for deletion is written");
    g_flash_write_fail_at = 3;
    err                   = nkv_del("del_pf");
    TEST_ASSERT(err == NKV_ERR_FLASH, "cleanup failure after deletion is reported");
    flash_fault_reset();

    cleanup_foreach_t result = {0};
    err                      = nkv_foreach(cleanup_foreach_cb, &result);
    TEST_ASSERT(err == NKV_OK && result.updates == 1 && result.value == new_val, "foreach returns only the new value");
    TEST_ASSERT(err == NKV_OK && result.deletes == 0, "foreach skips the deleted key");

    /* 模拟重启，不恢复快照，保留 Flash 上真实的重复 VALID 状态。 */
    reinit_nkv();
    err = nkv_get("upd_pf", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == new_val, "new value is visible after reboot");

    /* 重复更新同一个键，给源扇区留下可回收空间，直到完成一次 GC。 */
    nkv_instance_t* inst = nkv_get_instance();
    for (uint32_t i = 0; i < 1024 && !inst->gc_count; i++)
    {
        err = nkv_set_u32("f", i);
        if (err != NKV_OK)
            break;
    }
    TEST_ASSERT(err == NKV_OK && inst->gc_count > 0, "GC completed after cleanup failures");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "reboot after GC succeeds");
    err = nkv_get("upd_pf", &read_val, sizeof(read_val), &len);
    TEST_ASSERT(err == NKV_OK && read_val == new_val, "new value survives later GC");
    TEST_ASSERT(!nkv_exists("del_pf"), "deleted key stays absent after GC");

    print_usage();
}

/* B3: GC 掉电安全测试 */
static void test_powerfail_gc(void)
{
    printf("\n=== 16. GC 掉电安全测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "initialize before source erase failure");
    TEST_ASSERT(nkv_set_u32("cold", 42) == NKV_OK, "write key to migrate");
    g_flash_erase_fail_at = 1;
    nkv_err_t err         = NKV_OK;
    uint32_t  seq;
    for (seq = 0; seq < 1024; seq++)
    {
        err = nkv_set_u32("f", seq);
        if (err != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(err == NKV_ERR_FLASH && g_flash_erase_fail_at == -1, "GC source erase failure reported");
    flash_fault_reset();
    TEST_ASSERT(nkv_is_sector_valid(0), "source survives failed erase");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "restart after failed GC erase");
    uint32_t value = 0;
    TEST_ASSERT(nkv_get_u32("cold", &value) == NKV_OK && value == 42, "migrated value survives");
    TEST_ASSERT(nkv_get_u32("f", &value) == NKV_OK && value == seq, "update committed before GC survives");
    print_usage();
}

/* B4: 首次擦除失败时，直接从模拟 Flash 重启验证。 */
static void test_powerfail_format(void)
{
    printf("\n=== 17. Format 首次擦除失败测试 ===\n");
    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "initialize before format");
    TEST_ASSERT(nkv_set_u32("format_test_key", 0xDEADBEEF) == NKV_OK, "write value before format");
    g_flash_erase_fail_at = 1;
    TEST_ASSERT(nkv_format() == NKV_ERR_FLASH, "first erase failed");
    flash_fault_reset();
    TEST_ASSERT(reinit_nkv() == NKV_OK, "restart without restoring Flash");
    uint32_t value = 0;
    TEST_ASSERT(nkv_get_u32("format_test_key", &value) == NKV_OK && value == 0xDEADBEEF, "failed erase kept data");
    TEST_ASSERT(nkv_format() == NKV_OK, "format succeeds on retry");
    TEST_ASSERT(!nkv_exists("format_test_key"), "explicit format removed key");
    print_usage();
}

/* ==================== Group C: GC Correctness (22-27) ==================== */

/* C1: GC 无空闲扇区测试 */
static void test_gc_no_free_sector(void)
{
    printf("\n=== 18. GC 无空闲扇区测试 ===\n");

    /* 重新初始化 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    reinit_nkv();

    /* 填满所有扇区 */
    char     key[16];
    uint8_t  val[48];
    uint32_t write_count = 0;

    memset(val, 0xCC, sizeof(val));

    /* 写入足够多的数据以填满所有扇区 */
    for (int i = 0; i < 500; i++)
    {
        snprintf(key, sizeof(key), "fill_%d", i);
        nkv_err_t err = nkv_set(key, val, sizeof(val));
        if (err != NKV_OK)
            break;
        write_count++;
    }

    printf("  [INFO] Written %u entries to fill all sectors\n", (unsigned) write_count);

    /* 继续写入以触发GC（此时没有空闲扇区） */
    for (int i = 0; i < 100; i++)
    {
        snprintf(key, sizeof(key), "gc_trigger_%d", i);
        nkv_err_t err = nkv_set(key, val, sizeof(val));
        (void) err;
    }

    /* 验证数据完整性 */
    uint8_t read_val[48];
    uint8_t len;
    int     valid = 0;

    for (int i = 0; i < (int) write_count; i += 10)
    {
        snprintf(key, sizeof(key), "fill_%d", i);
        if (nkv_get(key, read_val, sizeof(read_val), &len) == NKV_OK)
            valid++;
    }

    printf("  [INFO] Verified %d entries after GC with no free sector\n", valid);
    TEST_ASSERT(valid > 0, "Data survives GC with no free sector");

    print_usage();
}

/* C3: GC 哈希冲突测试 */
static void test_gc_hash_collision(void)
{
    printf("\n=== 19. GC 哈希冲突测试 ===\n");

    /* 哈希函数: hash = 0; for each char: hash = hash * 31 + char; return hash & 0xFF */
    /* 寻找哈希冲突的键 */
    char    key1[8]         = {0};
    char    key2[8]         = {0};
    uint8_t found_collision = 0;

    /* 尝试一些已知可能冲突的键 */
    for (int i = 0; i < 256 && !found_collision; i++)
    {
        for (int j = i + 1; j < 256 && !found_collision; j++)
        {
            snprintf(key1, sizeof(key1), "k%d", i);
            snprintf(key2, sizeof(key2), "k%d", j);

            /* 计算哈希 */
            uint16_t hash1 = 0, hash2 = 0;
            for (int k = 0; k < (int) strlen(key1); k++)
                hash1 = hash1 * 31 + key1[k];
            for (int k = 0; k < (int) strlen(key2); k++)
                hash2 = hash2 * 31 + key2[k];

            if ((hash1 & 0xFF) == (hash2 & 0xFF))
            {
                found_collision = 1;
                printf("  [INFO] Found hash collision: '%s' and '%s' both hash to 0x%02X\n", key1, key2, hash1 & 0xFF);
            }
        }
    }

    if (!found_collision)
    {
        /* 使用硬编码的已知冲突键 */
        memcpy(key1, "Aa", 3);
        memcpy(key2, "BB", 3);
        found_collision = 1;
        printf("  [INFO] Using known collision keys: '%s' and '%s'\n", key1, key2);
    }

    /* 重新初始化 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    reinit_nkv();

    /* 写入两个哈希冲突的键 */
    uint32_t val1 = 0x11111111;
    uint32_t val2 = 0x22222222;
    nkv_set(key1, &val1, sizeof(val1));
    nkv_set(key2, &val2, sizeof(val2));

    /* 触发GC */
    char     key[16];
    uint32_t fill_val = 0x33333333;

    for (int i = 0; i < 200; i++)
    {
        snprintf(key, sizeof(key), "fill_%d", i);
        nkv_set(key, &fill_val, sizeof(fill_val));
    }

    /* 验证两个冲突键都还存在 */
    uint32_t read_val1 = 0, read_val2 = 0;
    uint8_t  len;

    nkv_err_t err1 = nkv_get(key1, &read_val1, sizeof(read_val1), &len);
    nkv_err_t err2 = nkv_get(key2, &read_val2, sizeof(read_val2), &len);

    TEST_ASSERT(err1 == NKV_OK && read_val1 == 0x11111111, "Collision key 1 survives GC");
    TEST_ASSERT(err2 == NKV_OK && read_val2 == 0x22222222, "Collision key 2 survives GC");

    print_usage();
}

/* C4: 增量GC序号回绕测试 */
#if NKV_INCREMENTAL_GC
static void test_gc_incremental_start(void)
{
    printf("\n=== 20. 增量GC序号回绕测试 ===\n");

    /* 重新初始化 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    reinit_nkv();

    nkv_instance_t* inst = nkv_get_instance();

    /* 手动设置 sector_seq 接近回绕点 */
    inst->sector_seq = 0xFFFE;

    /* 写入数据到多个扇区以产生不同的序号 */
    char     key[16];
    uint32_t val = 0x12345678;

    /* 先写入扇区0 */
    for (int i = 0; i < 50; i++)
    {
        snprintf(key, sizeof(key), "wrap_%d", i);
        nkv_set(key, &val, sizeof(val));
    }

    /* 继续写入，触发扇区切换和序号回绕 */
    for (int i = 50; i < 200; i++)
    {
        snprintf(key, sizeof(key), "wrap_%d", i);
        nkv_set(key, &val, sizeof(val));
    }

    printf("  [INFO] Final sector_seq=%u (should have wrapped)\n", inst->sector_seq);

    /* 验证数据完整性 */
    uint32_t read_val;
    uint8_t  len;
    int      valid = 0;

    for (int i = 0; i < 200; i += 10)
    {
        snprintf(key, sizeof(key), "wrap_%d", i);
        if (nkv_get(key, &read_val, sizeof(read_val), &len) == NKV_OK && read_val == 0x12345678)
            valid++;
    }

    TEST_ASSERT(valid > 0, "Data survives sector sequence wraparound");
    printf("  [INFO] Verified %d entries after sequence wraparound\n", valid);

    print_usage();
}
#endif

static int fail_gc_commit_read_once(uint32_t addr, uint8_t* buf, uint32_t len)
{
    /* 第四扇区首条是 f，紧随其后的是 GC 搬来的 x，提交前要读回首个对齐单元。 */
    uint32_t dest = 3 * TEST_SECTOR_SIZE + NKV_SECTOR_HDR_SIZE + 16;
    if (addr == dest && len == 4)
    {
        nkv_get_instance()->flash.read = mock_flash_read;
        return -1;
    }
    return mock_flash_read(addr, buf, len);
}

static void test_gc_commit_read_failure(void)
{
    printf("\n=== GC 提交读取失败后继续写入测试 ===\n");
    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "initialize before GC commit failure");
    TEST_ASSERT(nkv_set_u32("x", 42) == NKV_OK, "write a cold key before GC");

    /* 每扇区 255 条 16 字节记录。前三个扇区填满后，再写 f 触发 GC。 */
    uint32_t i;
    for (i = 0; i < 764; i++)
    {
        if (nkv_set_u32("f", i) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(i == 764, "fill three sectors before injecting the read fault");
    nkv_get_instance()->flash.read = fail_gc_commit_read_once;
    TEST_ASSERT(nkv_set_u32("f", i) == NKV_ERR_FLASH, "GC reports a failed read before committing the migrated key");
    TEST_ASSERT(nkv_get_instance()->flash.read == mock_flash_read, "GC commit read fault was injected");
    TEST_ASSERT(nkv_set_u32("y", 99) == NKV_OK, "a different key can be written without reboot");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "reboot after writing past the uncommitted record");
    uint32_t value = 0;
    TEST_ASSERT(nkv_get_u32("x", &value) == NKV_OK && value == 42, "GC source value survives the next write");
    TEST_ASSERT(nkv_get_u32("y", &value) == NKV_OK && value == 99, "next write survives reboot");
    print_usage();
}

static void test_gc_distinct_keys(void)
{
    printf("\n=== 无可回收记录时的容量测试 ===\n");
    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "initialize before testing distinct keys");

    /* 3 字节键配 255 字节值，对齐后每条 268 字节，每个 4 KiB 扇区容纳 15 条。 */
    char     key[8];
    uint8_t  data[255], readback[255];
    unsigned i;
    for (i = 0; i < 60; i++)
    {
        snprintf(key, sizeof(key), "k%02u", i);
        memset(data, (int) i, sizeof(data));
        if (nkv_set(key, data, sizeof(data)) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(i == 60, "GC preserves capacity for 60 distinct records");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "reboot after filling all four sectors");
    for (i = 0; i < 60; i++)
    {
        snprintf(key, sizeof(key), "k%02u", i);
        memset(data, (int) i, sizeof(data));
        uint8_t len = 0;
        if (nkv_get(key, readback, sizeof(readback), &len) != NKV_OK || len != sizeof(data) ||
            memcmp(readback, data, sizeof(data)) != 0)
        {
            break;
        }
    }
    TEST_ASSERT(i == 60, "all 60 full-length values survive reboot");
    print_usage();
}

#if NKV_INCREMENTAL_GC
static uint8_t g_first_key_reads;

static int fail_gc_lookup_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    /* 第一次读取源记录的键，第二次检查该记录是否为最新值。 */
    if (addr == NKV_SECTOR_HDR_SIZE + NKV_HEADER_SIZE && len == 1 && ++g_first_key_reads == 2)
        return -1;
    return mock_flash_read(addr, buf, len);
}

static void test_gc_lookup_read_failure(void)
{
    printf("\n=== GC 查找最新记录时读取失败测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    reinit_nkv();
    TEST_ASSERT(nkv_set_u32("x", 42) == NKV_OK, "write the only live key in the GC source");
    g_first_key_reads              = 0;
    nkv_get_instance()->flash.read = fail_gc_lookup_read;

    /* 重复更新同一键，直到增量 GC 触发读取故障。 */
    nkv_err_t err = NKV_OK;
    for (uint32_t i = 0; i < 1024 && g_first_key_reads < 2; i++)
    {
        err = nkv_set_u32("f", i);
        if (err != NKV_OK)
            break;
    }
    TEST_ASSERT(g_first_key_reads == 2, "GC lookup read failure was injected");
    TEST_ASSERT(err == NKV_ERR_FLASH, "automatic GC reports the Flash read error");
    TEST_ASSERT(nkv_is_sector_valid(0), "failed GC lookup leaves the source sector intact");
    TEST_ASSERT(reinit_nkv() == NKV_OK, "reboot after GC lookup failure succeeds");
    uint32_t value = 0;
    TEST_ASSERT(nkv_get_u32("x", &value) == NKV_OK && value == 42, "key survives a GC lookup read failure");
    print_usage();
}

/* C5: GC 迁移失败测试 */
static void test_gc_migrate_failure(void)
{
    printf("\n=== 21. GC 迁移失败测试 ===\n");

    memset(g_flash, 0xFF, sizeof(g_flash));
    TEST_ASSERT(reinit_nkv() == NKV_OK, "initialize before migration failure");

    /* 保留一批冷键，反复更新热键，保证有可回收空间和待迁移的记录。 */
    char key[16];
    for (unsigned i = 0; i < 8; i++)
    {
        snprintf(key, sizeof(key), "mig_%u", i);
        TEST_ASSERT(nkv_set_u32(key, i) == NKV_OK, "write cold value");
    }
    for (uint32_t i = 0; i < 1024 && !nkv_gc_active(); i++)
    {
        if (nkv_set_u32("hot", i) != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(nkv_gc_active(), "GC started before failure injection");
    g_flash_write_fail_at = 2;
    nkv_gc_step(10);
    TEST_ASSERT(g_flash_write_fail_at == -1 && !nkv_gc_active(), "GC aborted on failed commit");
    flash_fault_reset();
    TEST_ASSERT(reinit_nkv() == NKV_OK, "restart after interrupted migration");
    for (unsigned i = 0; i < 8; i++)
    {
        snprintf(key, sizeof(key), "mig_%u", i);
        uint32_t value;
        TEST_ASSERT(nkv_get_u32(key, &value) == NKV_OK && value == i, "all cold values survive interrupted GC");
    }
    print_usage();
}
#endif

/* C6: GC 压力测试 */
static void test_gc_stress(void)
{
    printf("\n=== 22. GC 压力测试 ===\n");

    /* 重新初始化 */
    memset(g_flash, 0xFF, sizeof(g_flash));
    reinit_nkv();

    /* 写入KV数据 */
    char     key[16];
    uint32_t kv_val = 0x11111111;

    /* 写入KV数据 */
    for (int i = 0; i < 100; i++)
    {
        snprintf(key, sizeof(key), "mix_%d", i);
        nkv_set(key, &kv_val, sizeof(kv_val));
    }

    /* 继续写入以触发GC */
    for (int i = 100; i < 250; i++)
    {
        snprintf(key, sizeof(key), "mix_%d", i);
        nkv_set(key, &kv_val, sizeof(kv_val));
    }

    /* 验证KV数据 */
    uint32_t read_kv;
    uint8_t  len;
    int      kv_valid = 0;

    for (int i = 0; i < 100; i += 10)
    {
        snprintf(key, sizeof(key), "mix_%d", i);
        if (nkv_get(key, &read_kv, sizeof(read_kv), &len) == NKV_OK && read_kv == 0x11111111)
            kv_valid++;
    }

    printf("  [INFO] KV valid: %d/10\n", kv_valid);

    TEST_ASSERT(kv_valid > 0, "KV entries survive GC stress");

    print_usage();
}

/* ==================== Group D: Cache + Validation (28-30) ==================== */

/* D1: 缓存无截断测试 */
#if NKV_CACHE_ENABLE
static void test_cache_no_truncation(void)
{
    printf("\n=== 23. 缓存无截断测试 ===\n");

    /* 格式化以确保干净状态 */
    nkv_format();

    /* 清除缓存 */
    nkv_cache_clear();

    /* 写入4字节值 */
    uint32_t val = 0xDEADBEEF;
    nkv_set("trunc_test", &val, sizeof(val));

    /* 完整读取（应填充缓存） */
    uint32_t read_full = 0;
    uint8_t  len;
    nkv_get("trunc_test", &read_full, sizeof(read_full), &len);
    TEST_ASSERT(read_full == 0xDEADBEEF, "Full read correct");

    /* 获取缓存统计 */
    nkv_cache_stats_t stats_before;
    nkv_cache_stats(&stats_before);

    /* 清除缓存 */
    nkv_cache_clear();

    /* 截断读取（2字节缓冲区） */
    uint16_t read_trunc = 0;
    nkv_get("trunc_test", &read_trunc, sizeof(read_trunc), &len);

    /* 再次清除缓存 */
    nkv_cache_clear();

    /* 从Flash完整读取 */
    uint32_t read_after = 0;
    nkv_get("trunc_test", &read_after, sizeof(read_after), &len);

    /* 验证数据完整性 */
    if (read_after != 0xDEADBEEF)
    {
        printf("  [DEBUG] Expected 0xDEADBEEF, got 0x%08X\n", (unsigned) read_after);
    }
    TEST_ASSERT(read_after == 0xDEADBEEF, "Data not corrupted by truncated read");

    print_usage();
}
#endif

/* D2: 缓存格式化清除测试 */
#if NKV_CACHE_ENABLE
static void test_cache_format_clears(void)
{
    printf("\n=== 24. 缓存格式化清除测试 ===\n");

    /* 清除缓存 */
    nkv_cache_clear();

    /* 写入键并读取以填充缓存 */
    uint32_t val = 0x11111111;
    nkv_set("fmt_test", &val, sizeof(val));

    uint32_t read_val;
    uint8_t  len;
    nkv_get("fmt_test", &read_val, sizeof(read_val), &len);

    /* 获取缓存命中统计 */
    nkv_cache_stats_t stats1;
    nkv_cache_stats(&stats1);

    /* 格式化 */
    nkv_format();

    /* 写入相同键的不同值 */
    uint32_t new_val = 0x22222222;
    nkv_set("fmt_test", &new_val, sizeof(new_val));

    /* 读取 */
    read_val = 0;
    nkv_get("fmt_test", &read_val, sizeof(read_val), &len);

    /* 验证新值被返回 */
    TEST_ASSERT(read_val == 0x22222222, "New value returned after format (not stale cache)");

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
    reinit_nkv();

    nkv_instance_t* inst = nkv_get_instance();

    /* 手动设置 sector_seq 接近 0xFFFE */
    inst->sector_seq = 0xFFFE;

    /* 写入数据直到触发扇区切换，导致序号回绕 */
    char     key[16];
    uint32_t val         = 0xABCDEF01;
    uint32_t write_count = 0;

    for (int i = 0; i < 1000; i++)
    {
        snprintf(key, sizeof(key), "wrap_%d", i);
        nkv_err_t err = nkv_set(key, &val, sizeof(val));
        if (err != NKV_OK)
            break;
        write_count++;

        /* 检查序号是否已回绕 */
        if (inst->sector_seq < 0xF000)
        {
            printf("  [INFO] Sequence wrapped at write %d, new seq=%u\n", i, inst->sector_seq);
            break;
        }
    }

    printf("  [INFO] Final sector_seq=%u\n", inst->sector_seq);

    /* 验证序号确实发生了回绕 */
    TEST_ASSERT(inst->sector_seq < 0xFF00, "Sector sequence wrapped around");

    /* 重新初始化以测试 nkv_scan 对回绕的处理 */
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    nkv_internal_init(&ops);
    nkv_scan();

    /* 验证重新扫描后系统状态正确 - 只需验证能找到有效的扇区 */
    printf("  [DEBUG] After scan: sector_seq=%u\n", inst->sector_seq);
    TEST_ASSERT(inst->sector_seq != 0xFFFF, "nkv_scan finds valid sector after wrap");

    /* 验证数据可访问 */
    uint32_t read_val;
    uint8_t  len;
    int      valid = 0;

    for (int i = 0; i < (int) write_count; i += 10)
    {
        snprintf(key, sizeof(key), "wrap_%d", i);
        if (nkv_get(key, &read_val, sizeof(read_val), &len) == NKV_OK && read_val == 0xABCDEF01)
            valid++;
    }

    TEST_ASSERT(valid > 0, "Data accessible after sequence wraparound");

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
    nkv_format();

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

    /* 批量读取 */
    const char*      keys[] = {"batch_a", "batch_b", "batch_x", "batch_c"};
    uint8_t          buffers[4][16];
    nkv_batch_item_t out_items[4] = {
        {.key = keys[0], .value = buffers[0], .len = sizeof(buffers[0])},
        {.key = keys[1], .value = buffers[1], .len = sizeof(buffers[1])},
        {.key = keys[2], .value = buffers[2], .len = sizeof(buffers[2])},
        {.key = keys[3], .value = buffers[3], .len = sizeof(buffers[3])},
    };
    uint8_t out_count;

    err = nkv_get_multi(keys, 4, out_items, &out_count);
    TEST_ASSERT(err == NKV_OK, "nkv_get_multi returns OK");
    TEST_ASSERT(out_count == 3, "nkv_get_multi found 3 items (batch_x not found)");
    keys[2] = "";
    err     = nkv_get_multi(keys, 4, out_items, &out_count);
    TEST_ASSERT(err == NKV_OK && out_count == 3, "an empty key does not hide other batch results");

    /* 验证读取的数据正确 */
    uint32_t read_val;
    for (uint8_t i = 0; i < out_count; i++)
    {
        if (strcmp(out_items[i].key, "batch_a") == 0)
        {
            memcpy(&read_val, out_items[i].value, sizeof(read_val));
            TEST_ASSERT(read_val == 110, "batch_a in multi-read == 110");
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
    nkv_format();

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
    nkv_set_ns("motor", "speed", &(uint32_t) {1000}, 4);
    nkv_set_ns("motor", "accel", &(uint32_t) {500}, 4);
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
    test_default_lookup_read_failure();
    test_scan_read_failure();
    test_scan_unknown_partition();
    test_powerfail_kv_set();
    test_update_cleanup_failure_gc_keeps_new_value();
    test_powerfail_gc();
    test_powerfail_format();

    /* ==================== Group C: GC Correctness (18-22) ==================== */
    test_gc_no_free_sector();
    test_gc_hash_collision();
    test_gc_commit_read_failure();

#if NKV_INCREMENTAL_GC
    test_gc_incremental_start();
    test_gc_migrate_failure();
    test_gc_lookup_read_failure();
#endif
    test_gc_distinct_keys();

    test_gc_stress();

    /* ==================== Group D: Cache + Validation (23-25) ==================== */
#if NKV_CACHE_ENABLE
    test_cache_no_truncation();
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
