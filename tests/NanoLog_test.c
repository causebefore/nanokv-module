/**
 * @file NanoLog_test.c
 * @brief NanoLog 功能测试
 * @note 使用内存模拟 4 个 Flash 扇区，支持 NOR Flash 1→0 写入语义
 */

#include "NanoLog.h"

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

static void flash_fault_reset(void)
{
    g_flash_read_fail_at  = -1;
    g_flash_write_fail_at = -1;
    g_flash_erase_fail_at = -1;
}

static int mock_flash_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    /* 不允许把下一扇区的数据拼到当前条目头中。 */
    if (flash_range_check(addr, len) != 0 || len > TEST_SECTOR_SIZE - addr % TEST_SECTOR_SIZE)
    {
        return -1;
    }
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

/* ==================== 辅助函数 ==================== */

static void setup_nlog(void)
{
    memset(g_flash, 0xFF, TEST_FLASH_SIZE);
    g_flash_write_count = 0;
    g_flash_erase_count = 0;
    flash_fault_reset();

    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    nkv_err_t err = nlog_init(&ops);
    TEST_ASSERT(err == NKV_OK, "nlog_init should return NKV_OK");
}

static void print_nlog_stats(void)
{
    nlog_stats_t stats;
    nlog_get_stats(&stats);
    printf("  [统计] entries=%u, used=%u/%u bytes, sectors=%u, next_seq=%u\n",
           (unsigned) stats.entry_count,
           (unsigned) stats.used_bytes,
           (unsigned) stats.total_bytes,
           (unsigned) stats.sector_count,
           (unsigned) stats.next_seq);
}

/* CRC16计算（与NanoLog.c一致，用于测试验证） */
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

/* ==================== 测试函数 ==================== */

static void test_format_and_init(void)
{
    printf("\n=== 1. 格式化与初始化测试 ===\n");

    /* 初始化Flash为0xFF */
    memset(g_flash, 0xFF, TEST_FLASH_SIZE);
    g_flash_write_count = 0;
    g_flash_erase_count = 0;

    nkv_flash_ops_t ops;
    build_flash_ops(&ops);

    /* 第一次初始化（无有效扇区，会触发格式化） */
    nkv_err_t err = nlog_init(&ops);
    TEST_ASSERT(err == NKV_OK, "nlog_init should return NKV_OK on fresh flash");

    nlog_instance_t* inst = nlog_get_instance();
    TEST_ASSERT(inst->initialized == 1, "initialized should be 1");
    TEST_ASSERT(inst->active_sector == 0, "active_sector should be 0");
    TEST_ASSERT(inst->write_offset == 4, "write_offset should be NLOG_ALIGNED_HDR_SIZE(4)");
    TEST_ASSERT(inst->next_seq == 1, "next_seq should be 1");
    TEST_ASSERT(inst->oldest_sector == 0, "oldest_sector should be 0");

    /* 测试格式化 */
    err = nlog_format();
    TEST_ASSERT(err == NKV_OK, "nlog_format should return NKV_OK");

    TEST_ASSERT(inst->initialized == 1, "after format, initialized should still be 1");
    TEST_ASSERT(inst->active_sector == 0, "after format, active_sector should be 0");
    TEST_ASSERT(inst->write_offset == 4, "after format, write_offset should be 4");
    TEST_ASSERT(inst->next_seq == 1, "after format, next_seq should be 1");
    TEST_ASSERT(inst->oldest_sector == 0, "after format, oldest_sector should be 0");

    print_nlog_stats();
}

static void test_write_basic(void)
{
    printf("\n=== 2. 基础写入测试 ===\n");

    setup_nlog();

    nlog_instance_t* inst           = nlog_get_instance();
    uint32_t         initial_offset = inst->write_offset;

    /* 写入几条不同级别的日志 */
    nkv_err_t err = nlog_write(NLOG_LEVEL_DEBUG, 1000, "debug", 5);
    TEST_ASSERT(err == NKV_OK, "write debug log should return NKV_OK");

    err = nlog_write(NLOG_LEVEL_INFO, 1001, "info", 4);
    TEST_ASSERT(err == NKV_OK, "write info log should return NKV_OK");

    err = nlog_write(NLOG_LEVEL_WARN, 1002, "warn", 4);
    TEST_ASSERT(err == NKV_OK, "write warn log should return NKV_OK");

    err = nlog_write(NLOG_LEVEL_ERROR, 1003, "error", 5);
    TEST_ASSERT(err == NKV_OK, "write error log should return NKV_OK");

    /* 验证偏移量增加 */
    TEST_ASSERT(inst->write_offset > initial_offset, "write_offset should increase after writes");

    /* 使用统计信息验证 */
    nlog_stats_t stats;
    nlog_get_stats(&stats);
    TEST_ASSERT(stats.entry_count == 4, "entry_count should be 4");
    TEST_ASSERT(stats.next_seq == 5, "next_seq should be 5");

    print_nlog_stats();
}

static void test_write_and_read(void)
{
    printf("\n=== 3. 写入与读取测试 ===\n");

    setup_nlog();

    /* 写入5条已知数据的日志 */
    const char*  data[]       = {"Hello", "World", "Test", "NanoLog", "Complete"};
    uint8_t      lens[]       = {5, 5, 4, 7, 8};
    uint32_t     timestamps[] = {1000, 2000, 3000, 4000, 5000};
    nlog_level_t levels[]     = {NLOG_LEVEL_DEBUG, NLOG_LEVEL_INFO, NLOG_LEVEL_WARN, NLOG_LEVEL_ERROR, NLOG_LEVEL_INFO};

    for (int i = 0; i < 5; i++)
    {
        nkv_err_t err = nlog_write(levels[i], timestamps[i], data[i], lens[i]);
        TEST_ASSERT(err == NKV_OK, "write should succeed");
    }

    /* 使用迭代器读取并验证 */
    nlog_iter_t       iter;
    nlog_entry_info_t info;
    char              read_buf[32];

    nlog_iter_init(&iter);

    int count = 0;
    while (nlog_iter_next(&iter, &info))
    {
        nkv_err_t err = nlog_iter_read(&info, read_buf, sizeof(read_buf));
        TEST_ASSERT(err == NKV_OK, "read should succeed");

        TEST_ASSERT(info.seq == (uint32_t) (count + 1), "seq should match");
        TEST_ASSERT(info.timestamp == timestamps[count], "timestamp should match");
        TEST_ASSERT(info.level == (uint8_t) levels[count], "level should match");
        TEST_ASSERT(info.data_len == lens[count], "data_len should match");
        TEST_ASSERT(memcmp(read_buf, data[count], lens[count]) == 0, "data content should match");

        count++;
    }

    TEST_ASSERT(count == 5, "should read exactly 5 entries");

    print_nlog_stats();
}

static void test_iterator_order(void)
{
    printf("\n=== 4. 迭代器顺序测试（旧到新）===\n");

    setup_nlog();

    /* 写入10条日志 */
    char buf[16];
    for (int i = 0; i < 10; i++)
    {
        snprintf(buf, sizeof(buf), "entry%d", i);
        nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, (uint32_t) (i * 100), buf, strlen(buf));
        TEST_ASSERT(err == NKV_OK, "write should succeed");
    }

    /* 迭代验证顺序 */
    nlog_iter_t       iter;
    nlog_entry_info_t info;

    nlog_iter_init(&iter);

    uint32_t prev_seq = 0;
    int      count    = 0;

    while (nlog_iter_next(&iter, &info))
    {
        TEST_ASSERT(info.seq > prev_seq, "seq should be strictly increasing");
        prev_seq = info.seq;
        count++;
    }

    TEST_ASSERT(count == 10, "should iterate all 10 entries");
    TEST_ASSERT(prev_seq == 10, "last seq should be 10");

    print_nlog_stats();
}

static void test_sector_rotation(void)
{
    printf("\n=== 5. 扇区轮转测试 ===\n");

    setup_nlog();

    nlog_instance_t* inst           = nlog_get_instance();
    uint8_t          initial_sector = inst->active_sector;

    /* 计算：扇区大小4096，头4字节，每个条目(5字节数据)约20字节对齐
     * 约 (4096-4)/20 ≈ 204 条目每扇区
     * 写超过204条触发轮转 */

    /* 写入足够数据填满sector 0 */
    const char* data = "test";
    uint8_t     len  = 4;

    for (int i = 0; i < 210; i++)
    {
        nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, (uint32_t) i, data, len);
        TEST_ASSERT(err == NKV_OK, "write should succeed");
    }

    /* 验证活跃扇区已变化 */
    TEST_ASSERT(inst->active_sector != initial_sector, "active_sector should change after filling sector 0");
    TEST_ASSERT(inst->active_sector == 1, "should rotate to sector 1");

    /* 验证所有条目仍然可读 */
    nlog_stats_t stats;
    nlog_get_stats(&stats);
    TEST_ASSERT(stats.entry_count == 210, "all 210 entries should be readable");

    /* 使用迭代器验证所有条目 */
    nlog_iter_t       iter;
    nlog_entry_info_t info;

    nlog_iter_init(&iter);

    int count = 0;
    while (nlog_iter_next(&iter, &info))
    {
        count++;
    }

    TEST_ASSERT(count == 210, "iterator should see all 210 entries");

    print_nlog_stats();
}

static void test_fifo_eviction(void)
{
    printf("\n=== 6. FIFO淘汰测试 ===\n");

    setup_nlog();

    nlog_instance_t* inst = nlog_get_instance();

    /* 填满所有4个扇区并触发回绕
     * 每扇区约204条目，4扇区约816条目
     * 写超过816条目会触发淘汰 */

    const char* data = "test";
    uint8_t     len  = 4;

    /* 写入足够数据填满4个扇区再多一些 */
    for (int i = 0; i < 900; i++)
    {
        nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, (uint32_t) i, data, len);
        TEST_ASSERT(err == NKV_OK, "write should succeed");
    }

    /* 验证oldest_sector已更新 */
    TEST_ASSERT(inst->oldest_sector != 0, "oldest_sector should change after wrap-around");

    /* 验证统计信息 - 应该少于900条目（因为有些被淘汰） */
    nlog_stats_t stats;
    nlog_get_stats(&stats);
    TEST_ASSERT(stats.entry_count < 900, "entry_count should be less than 900 after eviction");

    /* 验证最早的条目已经被淘汰 */
    nlog_iter_t       iter;
    nlog_entry_info_t info;

    nlog_iter_init(&iter);

    uint32_t first_seq = 0;
    if (nlog_iter_next(&iter, &info))
    {
        first_seq = info.seq;
    }

    /* 最早的条目序号应该大于1（因为被淘汰了） */
    TEST_ASSERT(first_seq > 1, "oldest surviving entry seq should be > 1");

    /* 验证最新的条目存在 */
    TEST_ASSERT(stats.next_seq == 901, "next_seq should be 901");

    print_nlog_stats();
}

static void test_power_fail_write(void)
{
    printf("\n=== 7. 掉电安全测试（写入中断）===\n");

    setup_nlog();

    /* 正常写入几条 */
    nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, 1000, "first", 5);
    TEST_ASSERT(err == NKV_OK, "first write should succeed");

    err = nlog_write(NLOG_LEVEL_INFO, 1001, "second", 6);
    TEST_ASSERT(err == NKV_OK, "second write should succeed");

    /* 保存状态快照 */
    flash_snapshot_save();

    /* 设置故障注入，在下次写入时失败 */
    g_flash_write_fail_at = 1; /* 第一次写就失败 */

    /* 尝试写入，应该失败 */
    err = nlog_write(NLOG_LEVEL_INFO, 1002, "failed", 6);
    TEST_ASSERT(err != NKV_OK, "write should fail with fault injection");

    TEST_ASSERT(memcmp(g_flash, g_flash_snapshot, sizeof(g_flash)) == 0, "first write failure preserves Flash");
    flash_fault_reset();

    /* 模拟重启：清零全局状态重新初始化 */
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);

    /* 直接清零实例（模拟重启） */
    memset(nlog_get_instance(), 0, sizeof(nlog_instance_t));

    /* 重新初始化 */
    err = nlog_init(&ops);
    TEST_ASSERT(err == NKV_OK, "re-init should succeed");

    /* 验证之前的条目仍然可读 */
    nlog_stats_t stats;
    nlog_get_stats(&stats);
    TEST_ASSERT(stats.entry_count == 2, "should have 2 valid entries (failed one skipped)");
    TEST_ASSERT(stats.next_seq == 3, "next_seq should be 3 (accounting for failed write)");

    /* 验证可以正常写入新条目 */
    err = nlog_write(NLOG_LEVEL_INFO, 1003, "after_recovery", 14);
    TEST_ASSERT(err == NKV_OK, "write after recovery should succeed");

    nlog_get_stats(&stats);
    TEST_ASSERT(stats.entry_count == 3, "should now have 3 entries");

    print_nlog_stats();
}

static void test_crc_verification(void)
{
    printf("\n=== 8. CRC校验测试 ===\n");

    setup_nlog();

    const char* data = "Hello, NanoLog!";
    uint8_t     len  = (uint8_t) strlen(data);

    nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, 12345, data, len);
    TEST_ASSERT(err == NKV_OK, "write should succeed");

    /* 读取Flash原始数据并验证CRC */
    nlog_iter_t       iter;
    nlog_entry_info_t info;

    nlog_iter_init(&iter);
    uint8_t found = nlog_iter_next(&iter, &info);
    TEST_ASSERT(found, "should find the entry");

    /* 读取条目数据 */
    uint8_t buf[NLOG_MAX_DATA_LEN];
    err = nlog_iter_read(&info, buf, (uint8_t) info.data_len);
    TEST_ASSERT(err == NKV_OK, "read should succeed");

    /* 验证数据内容 */
    TEST_ASSERT(memcmp(buf, data, len) == 0, "data should match");

    /* 手动读取Flash验证CRC
     * 条目从扇区基地址 + 4 (头) 开始
     * CRC在 NLOG_HEADER_SIZE + data_len 偏移处 */
    uint32_t sector_base = 0;               /* sector 0 */
    uint32_t entry_addr  = sector_base + 4; /* NLOG_ALIGNED_HDR_SIZE */

    uint8_t raw_buf[32];
    err = mock_flash_read(entry_addr, raw_buf, NLOG_HEADER_SIZE + len + NLOG_CRC_SIZE);
    TEST_ASSERT(err == 0, "raw read should succeed");

    /* 提取存储的CRC (从data之后的位置) */
    uint16_t stored_crc;
    memcpy(&stored_crc, raw_buf + NLOG_HEADER_SIZE + len, sizeof(stored_crc));

    /* 计算期望的CRC: 覆盖 seq(4) + timestamp(4) + level(1) + data_len(1) + data(len) = 10 + len */
    uint16_t expected_crc = calc_crc16(raw_buf + 2, 10 + len);

    TEST_ASSERT(stored_crc == expected_crc, "stored CRC should match calculated CRC");

    print_nlog_stats();
}

static void test_stats(void)
{
    printf("\n=== 9. 统计信息测试 ===\n");

    setup_nlog();

    /* 写入N条日志 */
    const int N = 50;
    for (int i = 0; i < N; i++)
    {
        nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, (uint32_t) i, "test", 4);
        TEST_ASSERT(err == NKV_OK, "write should succeed");
    }

    /* 获取统计 */
    nlog_stats_t stats;
    nlog_get_stats(&stats);

    TEST_ASSERT(stats.entry_count == (uint32_t) N, "entry_count should equal N");
    TEST_ASSERT(stats.used_bytes > 0, "used_bytes should be > 0");
    TEST_ASSERT(stats.total_bytes == TEST_FLASH_SIZE, "total_bytes should equal flash size");
    TEST_ASSERT(stats.sector_count == TEST_SECTOR_COUNT, "sector_count should be 4");
    TEST_ASSERT(stats.next_seq == (uint32_t) (N + 1), "next_seq should be N+1");

    printf("  [信息] used_bytes=%u, per_entry_avg=%.1f\n", (unsigned) stats.used_bytes, (double) stats.used_bytes / N);

    print_nlog_stats();
}

static void test_null_params(void)
{
    printf("\n=== 10. 空参数测试 ===\n");

    setup_nlog();

    /* 测试 nlog_write with NULL data and len>0 */
    nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, 1000, NULL, 5);
    TEST_ASSERT(err == NKV_ERR_INVALID, "write with NULL data and len>0 should return NKV_ERR_INVALID");

    /* 测试 nlog_write with len > NLOG_MAX_DATA_LEN */
    uint8_t big_buf[300];
    err = nlog_write(NLOG_LEVEL_INFO, 1000, big_buf, 250);
    TEST_ASSERT(err == NKV_ERR_INVALID, "write with len > 200 should return NKV_ERR_INVALID");

    /* 测试 nlog_iter_init with NULL - 不应该崩溃 */
    nlog_iter_init(NULL);
    TEST_ASSERT(1, "iter_init with NULL should not crash");

    /* 测试 nlog_iter_read with NULL - 应该返回错误 */
    nlog_entry_info_t info = {0};
    err                    = nlog_iter_read(&info, NULL, 10);
    TEST_ASSERT(err == NKV_ERR_INVALID, "iter_read with NULL buf should return NKV_ERR_INVALID");

    err = nlog_iter_read(NULL, big_buf, 10);
    TEST_ASSERT(err == NKV_ERR_INVALID, "iter_read with NULL info should return NKV_ERR_INVALID");

    uint32_t writes_before = g_flash_write_count;
    uint32_t erases_before = g_flash_erase_count;
    err                    = nlog_write((nlog_level_t) 99, 1000, "bad", 3);
    TEST_ASSERT(err == NKV_ERR_INVALID, "write with invalid level should return NKV_ERR_INVALID");
    err = nlog_write((nlog_level_t) -1, 1000, "bad", 3);
    TEST_ASSERT(err == NKV_ERR_INVALID, "write with negative level should return NKV_ERR_INVALID");

    /* 单字节枚举在传参时已将 256 截断为 0，无法用它测试函数内的校验。 */
    if (sizeof(nlog_level_t) > sizeof(uint8_t))
    {
        err = nlog_write((nlog_level_t) 256, 1000, "bad", 3);
        TEST_ASSERT(err == NKV_ERR_INVALID, "level 256 must not be truncated to DEBUG");
    }
    TEST_ASSERT(g_flash_write_count == writes_before, "invalid levels must not write to Flash");
    TEST_ASSERT(g_flash_erase_count == erases_before, "invalid levels must not erase Flash");

    /* 测试 nlog_get_stats with NULL - 不应该崩溃 */
    nlog_get_stats(NULL);
    TEST_ASSERT(1, "get_stats with NULL should not crash");

    print_nlog_stats();
}

static void test_max_data_len(void)
{
    printf("\n=== 11. 最大数据长度测试 ===\n");

    setup_nlog();

    /* 创建最大长度的数据 */
    uint8_t data[NLOG_MAX_DATA_LEN];
    for (int i = 0; i < NLOG_MAX_DATA_LEN; i++)
    {
        data[i] = (uint8_t) (i & 0xFF);
    }

    /* 写入最大长度数据 */
    nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, 1000, data, NLOG_MAX_DATA_LEN);
    TEST_ASSERT(err == NKV_OK, "write with max data len should succeed");

    /* 读取并验证 */
    nlog_iter_t       iter;
    nlog_entry_info_t info;
    uint8_t           read_buf[NLOG_MAX_DATA_LEN];

    nlog_iter_init(&iter);
    uint8_t found = nlog_iter_next(&iter, &info);
    TEST_ASSERT(found, "should find the entry");
    TEST_ASSERT(info.data_len == NLOG_MAX_DATA_LEN, "data_len should be 200");

    err = nlog_iter_read(&info, read_buf, sizeof(read_buf));
    TEST_ASSERT(err == NKV_OK, "read should succeed");
    TEST_ASSERT(memcmp(read_buf, data, NLOG_MAX_DATA_LEN) == 0, "data should match exactly");

    print_nlog_stats();
}

static void test_zero_len_data(void)
{
    printf("\n=== 12. 零长度数据测试 ===\n");

    setup_nlog();

    /* 写入零长度数据 */
    nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, 1000, NULL, 0);
    TEST_ASSERT(err == NKV_OK, "write with len=0 should succeed");

    /* 读取并验证 */
    nlog_iter_t       iter;
    nlog_entry_info_t info;

    nlog_iter_init(&iter);
    uint8_t found = nlog_iter_next(&iter, &info);
    TEST_ASSERT(found, "should find the entry");
    TEST_ASSERT(info.data_len == 0, "data_len should be 0");
    TEST_ASSERT(info.seq == 1, "seq should be 1");
    TEST_ASSERT(info.timestamp == 1000, "timestamp should be 1000");

    print_nlog_stats();
}

static void test_reinit_recovery(void)
{
    printf("\n=== 13. 重新初始化恢复测试 ===\n");

    setup_nlog();

    /* 写入若干条目 */
    for (int i = 0; i < 20; i++)
    {
        nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, (uint32_t) (1000 + i), "test", 4);
        TEST_ASSERT(err == NKV_OK, "write should succeed");
    }

    /* 记录统计 */
    nlog_stats_t stats_before;
    nlog_get_stats(&stats_before);

    /* 模拟重启：清零全局状态 */
    memset(nlog_get_instance(), 0, sizeof(nlog_instance_t));

    /* 重新初始化 */
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    nkv_err_t err = nlog_init(&ops);
    TEST_ASSERT(err == NKV_OK, "re-init should succeed");

    /* 验证状态恢复 */
    nlog_instance_t* inst = nlog_get_instance();
    TEST_ASSERT(inst->initialized == 1, "should be initialized");
    TEST_ASSERT(inst->next_seq == stats_before.next_seq, "next_seq should match after recovery");

    /* 验证所有条目可读 */
    nlog_stats_t stats_after;
    nlog_get_stats(&stats_after);
    TEST_ASSERT(stats_after.entry_count == stats_before.entry_count, "entry_count should match after recovery");

    /* 使用迭代器验证 */
    nlog_iter_t       iter;
    nlog_entry_info_t info;

    nlog_iter_init(&iter);

    int count = 0;
    while (nlog_iter_next(&iter, &info))
    {
        count++;
    }

    TEST_ASSERT(count == 20, "should read all 20 entries after recovery");

    print_nlog_stats();
}

static void test_many_entries_stress(void)
{
    printf("\n=== 14. 压力测试（1000+条目）===\n");

    setup_nlog();

    const int N = 1000;
    char      buf[16];

    timer_start();

    for (int i = 0; i < N; i++)
    {
        snprintf(buf, sizeof(buf), "entry%d", i);
        nkv_err_t err = nlog_write(NLOG_LEVEL_INFO, (uint32_t) i, buf, strlen(buf));
        if (err != NKV_OK)
        {
            TEST_ASSERT(0, "write should not fail in stress test");
            break;
        }
    }

    double elapsed_us = timer_elapsed_us();
    double avg_us     = elapsed_us / N;

    /* 验证条目数 */
    nlog_stats_t stats;
    nlog_get_stats(&stats);

    /* 注意：由于FIFO淘汰，可能不是全部1000条都在 */
    TEST_ASSERT(stats.entry_count > 0, "should have some entries");

    printf("  [性能] %d entries written in %.2f ms (avg %.2f us/entry)\n", N, elapsed_us / 1000.0, avg_us);

    /* 验证迭代器可以遍历所有现存条目 */
    nlog_iter_t       iter;
    nlog_entry_info_t info;

    nlog_iter_init(&iter);

    int count = 0;
    while (nlog_iter_next(&iter, &info))
    {
        count++;
    }

    TEST_ASSERT(count == (int) stats.entry_count, "iterator count should match stats");

    print_nlog_stats();
}

static void test_init_read_failure(void)
{
    printf("\n=== 15. 初始化读取失败保护 ===\n");

    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    setup_nlog();
    for (uint32_t i = 0; i < 10; i++)
    {
        TEST_ASSERT(nlog_write(NLOG_LEVEL_INFO, i, "test", 4) == NKV_OK, "write should succeed");
    }

    /* 逐次注入单次读故障，直到完整扫描结束也未命中故障点。 */
    flash_snapshot_save();
    uint32_t writes_before = g_flash_write_count;
    uint32_t erases_before = g_flash_erase_count;
    for (int32_t i = 1;; i++)
    {
        g_flash_read_fail_at = i;
        nkv_err_t err        = nlog_init(&ops);
        if (g_flash_read_fail_at > 0)
        {
            TEST_ASSERT(err == NKV_OK, "re-init should succeed when reads recover");
            break;
        }
        TEST_ASSERT(err == NKV_ERR_FLASH, "init should propagate read errors");
        TEST_ASSERT(!nlog_get_instance()->initialized, "failed scan must not enable writes");
        TEST_ASSERT(memcmp(g_flash, g_flash_snapshot, sizeof(g_flash)) == 0, "failed scan preserves Flash");
    }
    flash_fault_reset();
    TEST_ASSERT(g_flash_write_count == writes_before, "scan must not write after read failure");
    TEST_ASSERT(g_flash_erase_count == erases_before, "scan must not erase after read failure");
    nlog_stats_t stats;
    nlog_get_stats(&stats);
    TEST_ASSERT(stats.entry_count == 10, "all entries should survive read failures");

    /* 空白分区首次初始化也要区分空白检查失败和需要擦除。 */
    memset(g_flash, 0xFF, TEST_FLASH_SIZE);
    g_flash_read_fail_at = TEST_SECTOR_COUNT + 1;
    TEST_ASSERT(nlog_init(&ops) == NKV_ERR_FLASH, "blank check should propagate read errors");
    TEST_ASSERT(g_flash_erase_count == erases_before, "failed blank check must not erase Flash");
    TEST_ASSERT(g_flash_write_count == writes_before, "failed blank check must not write Flash");
    flash_fault_reset();
}

static void test_iterator_sector_end(void)
{
    printf("\n=== 16. 迭代器跨扇区边界 ===\n");

    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    uint8_t data[30] = {0};
    /* 4 + 93 × 44 = 4096。缩短第 93 条，使扇区尾部分别剩余 0、4、8 字节。 */
    for (uint8_t tail = 0; tail < NLOG_HEADER_SIZE; tail += ops.align)
    {
        setup_nlog();
        for (uint32_t seq = 1; seq <= 94; seq++)
        {
            uint8_t len = (seq == 93) ? sizeof(data) - tail : sizeof(data);
            TEST_ASSERT(nlog_write(NLOG_LEVEL_INFO, seq, data, len) == NKV_OK, "write should succeed");
        }
        for (uint8_t reboot = 0; reboot <= 1; reboot++)
        {
            if (reboot)
            {
                TEST_ASSERT(nlog_init(&ops) == NKV_OK, "re-init should succeed after rotation");
            }
            nlog_iter_t       iter;
            nlog_entry_info_t info;
            nlog_iter_init(&iter);
            uint32_t count = 0;
            while (nlog_iter_next(&iter, &info))
            {
                count++;
                TEST_ASSERT(info.seq == count, "entry sequence should be continuous");
            }
            TEST_ASSERT(count == 94, "iterator should reach entry 94 in the next sector");
        }
    }
}

static void check_rejected_partition(const nkv_flash_ops_t* ops)
{
    uint32_t writes_before = g_flash_write_count;
    uint32_t erases_before = g_flash_erase_count;
    flash_snapshot_save();
    TEST_ASSERT(nlog_init(ops) == NKV_ERR_INVALID, "init must reject a foreign partition");
    TEST_ASSERT(!nlog_get_instance()->initialized, "foreign partition must not enable writes");
    TEST_ASSERT(g_flash_write_count == writes_before, "init must not write foreign data");
    TEST_ASSERT(g_flash_erase_count == erases_before, "init must not erase foreign data");
    TEST_ASSERT(memcmp(g_flash, g_flash_snapshot, TEST_FLASH_SIZE) == 0, "foreign data must be unchanged");
}

static void test_foreign_partition(void)
{
    printf("\n=== 17. 保护 v4、v5 KV 分区和未知数据 ===\n");

    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    memset(g_flash, 0xFF, TEST_FLASH_SIZE);
    g_flash[TEST_FLASH_SIZE - 1] = 0;
    check_rejected_partition(&ops);

    /* 仅有 KV 头和混有日志头的情况都要覆盖，避免仅靠非空分区检查通过测试。 */
    const uint16_t          v4[]      = {0x4B56u, 1u};
    const uint32_t          v5        = NKV_AREA_MAGIC;
    const nlog_sector_hdr_t log_hdr   = {.magic = NLOG_MAGIC, .seq = 1};
    const void*             headers[] = {v4, &v5};
    for (size_t i = 0; i < sizeof(headers) / sizeof(headers[0]); i++)
    {
        memset(g_flash, 0xFF, TEST_FLASH_SIZE);
        memcpy(&g_flash[TEST_FLASH_SIZE - TEST_SECTOR_SIZE], headers[i], sizeof(v5));
        check_rejected_partition(&ops);
        memcpy(g_flash, &log_hdr, sizeof(log_hdr));
        check_rejected_partition(&ops);
    }

    TEST_ASSERT(nlog_format() == NKV_OK, "explicit format should replace foreign data");
    TEST_ASSERT(nlog_init(&ops) == NKV_OK, "formatted partition should initialize");
    TEST_ASSERT(nlog_write(NLOG_LEVEL_INFO, 0, "test", 4) == NKV_OK, "formatted partition should accept logs");
}

static void test_max_sector_count(void)
{
    printf("\n=== 18. 255 个扇区和扇区序号回绕 ===\n");

    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.sector_count = UINT8_MAX;
    ops.sector_size  = 64;
    memset(g_flash, 0xFF, TEST_FLASH_SIZE);
    nlog_sector_hdr_t oldest = {.magic = NLOG_MAGIC, .seq = UINT16_MAX};
    nlog_sector_hdr_t active = {.magic = NLOG_MAGIC, .seq = 0};
    memcpy(&g_flash[(ops.sector_count - 1) * ops.sector_size], &oldest, sizeof(oldest));
    memcpy(g_flash, &active, sizeof(active));

    /* 限制空扇区的扫描次数，避免 8 位计数器回绕时测试挂起。 */
    g_flash_read_fail_at = 4 * ops.sector_count;
    TEST_ASSERT(nlog_init(&ops) == NKV_OK, "init should finish scanning 255 sectors");
    flash_fault_reset();
    TEST_ASSERT(nlog_get_instance()->active_sector == 0, "sequence 0 follows UINT16_MAX");
    TEST_ASSERT(nlog_get_instance()->oldest_sector == 254, "last sector should be oldest");
}

static void check_committed_entries(void)
{
    nlog_iter_t       iter;
    nlog_entry_info_t info       = {0};
    const char*       expected[] = {"first", "fresh"};
    nlog_iter_init(&iter);
    for (uint32_t i = 0; i < 2; i++)
    {
        char data[5] = {0};
        TEST_ASSERT(nlog_iter_next(&iter, &info), "committed entry should be visible");
        TEST_ASSERT(info.seq == i + 1, "only committed entries should consume sequence numbers");
        TEST_ASSERT(nlog_iter_read(&info, data, sizeof(data)) == NKV_OK, "entry CRC should be valid");
        TEST_ASSERT(memcmp(data, expected[i], sizeof(data)) == 0, "entry should retain the original payload");
    }
    TEST_ASSERT(!nlog_iter_next(&iter, &info), "uncommitted entry should be skipped");
    TEST_ASSERT(nlog_get_instance()->next_seq == 3, "next sequence should follow the last committed entry");
}

static void test_append_after_commit_failure(void)
{
    printf("\n=== 19. 提交失败后立即追加 ===\n");

    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    for (uint8_t fail_read = 0; fail_read <= 1; fail_read++)
    {
        setup_nlog();
        TEST_ASSERT(nlog_write(NLOG_LEVEL_INFO, 1, "first", 5) == NKV_OK, "first write should succeed");

        /* WRITING 已完整写入，分别使提交 VALID 所需的读取和写入失败。 */
        g_flash_read_fail_at  = fail_read ? 1 : -1;
        g_flash_write_fail_at = fail_read ? -1 : 2;
        TEST_ASSERT(nlog_write(NLOG_LEVEL_INFO, 2, "stale", 5) == NKV_ERR_FLASH, "commit should fail");
        flash_fault_reset();
        TEST_ASSERT(nlog_write(NLOG_LEVEL_INFO, 3, "fresh", 5) == NKV_OK, "append should succeed without reboot");
        check_committed_entries();
        TEST_ASSERT(nlog_init(&ops) == NKV_OK, "re-init should succeed after retry");
        check_committed_entries();
    }
}

/* ==================== main ==================== */

int main(void)
{
    console_init();
    timer_init();

    printf("========================================\n");
    printf("  NanoLog 测试套件\n");
    printf("========================================\n");

    test_format_and_init();
    test_write_basic();
    test_write_and_read();
    test_iterator_order();
    test_sector_rotation();
    test_fifo_eviction();
    test_power_fail_write();
    test_crc_verification();
    test_stats();
    test_null_params();
    test_max_data_len();
    test_zero_len_data();
    test_reinit_recovery();
    test_many_entries_stress();
    test_init_read_failure();
    test_iterator_sector_end();
    test_foreign_partition();
    test_max_sector_count();
    test_append_after_commit_failure();

    printf("\n========================================\n");
    printf("  测试结果: %u PASS / %u FAIL\n", g_test_pass, g_test_fail);
    printf("========================================\n");

    return (g_test_fail > 0) ? -1 : 0;
}
