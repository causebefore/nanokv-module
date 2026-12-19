/**
 * @file test_partitions.c
 * @brief 在同一块 RAM 上按 STM32F407 示例地址回归 KV 与日志分区
 */

#include "NanoKV_port.h"
#include "NanoLog.h"
#include "unity.h"

#include <string.h>

#define FLASH_SIZE (4u * NKV_SECTOR_SIZE)

static uint8_t g_flash[FLASH_SIZE];

static int mock_flash_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    uint32_t offset = addr - NKV_FLASH_BASE;
    if (offset >= FLASH_SIZE || len > FLASH_SIZE - offset)
    {
        return -1;
    }
    memcpy(buf, &g_flash[offset], len);
    return 0;
}

static int mock_flash_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    uint32_t offset = addr - NKV_FLASH_BASE;
    if (offset >= FLASH_SIZE || len > FLASH_SIZE - offset || addr % 4 || len % 4)
    {
        return -1;
    }
    for (uint32_t i = 0; i < len; i++)
    {
        g_flash[offset + i] &= buf[i];
    }
    return 0;
}

static int mock_flash_erase(uint32_t addr)
{
    uint32_t offset = addr - NKV_FLASH_BASE;
    if (offset >= FLASH_SIZE || offset % NKV_SECTOR_SIZE)
    {
        return -1;
    }
    memset(&g_flash[offset], 0xFF, NKV_SECTOR_SIZE);
    return 0;
}

void setUp(void)
{
    memset(g_flash, 0xFF, sizeof(g_flash));
    nkv_port_bind(mock_flash_read, mock_flash_write, mock_flash_erase);
}

void tearDown(void)
{
}

/* 一条 255 字节的值加单字节键占 264 字节，第 993 次写入会跨过两个 128 KiB 扇区。 */
static void write_through_two_sectors(void)
{
    uint8_t data[255] = {0};
    for (uint32_t seq = 1; seq <= 993; seq++)
    {
        memcpy(data, &seq, sizeof(seq));
        TEST_ASSERT_EQUAL_INT(NKV_OK, nkv_set("k", data, sizeof(data)));
    }
}

static void check_latest_value(void)
{
    uint8_t  data[255];
    uint32_t seq;
    TEST_ASSERT_EQUAL_INT(NKV_OK, nkv_get("k", data, sizeof(data), NULL));
    memcpy(&seq, data, sizeof(seq));
    TEST_ASSERT_EQUAL_UINT32(993, seq);
}

static void test_partition_isolation(void)
{
    TEST_ASSERT_EQUAL_INT(NKV_OK, nkv_init());
    nkv_flash_ops_t log = nkv_port_log_ops();
    TEST_ASSERT_EQUAL_INT(NKV_OK, nlog_init(&log));
    TEST_ASSERT_EQUAL_INT(NKV_OK, nlog_write(NLOG_LEVEL_INFO, 1, "boot", 4));
    write_through_two_sectors();
    TEST_ASSERT_EQUAL_INT(NKV_OK, nlog_init(&log));
    nlog_stats_t stats;
    nlog_get_stats(&stats);
    TEST_ASSERT_EQUAL_UINT32(1, stats.entry_count);

    TEST_ASSERT_EQUAL_INT(NKV_OK, nlog_format());
    TEST_ASSERT_EQUAL_INT(NKV_OK, nkv_init());
    check_latest_value();
    TEST_ASSERT_EQUAL_INT(NKV_OK, nlog_write(NLOG_LEVEL_INFO, 2, "test", 4));
    TEST_ASSERT_EQUAL_INT(NKV_OK, nkv_format());
    TEST_ASSERT_EQUAL_INT(NKV_OK, nlog_init(&log));
    nlog_iter_t       iter;
    nlog_entry_info_t info;
    char              data[4];
    nlog_iter_init(&iter);
    TEST_ASSERT_TRUE(nlog_iter_next(&iter, &info));
    TEST_ASSERT_EQUAL_INT(NKV_OK, nlog_iter_read(&info, data, sizeof(data)));
    TEST_ASSERT_EQUAL_MEMORY("test", data, sizeof(data));
}

static void test_old_four_sector_kv_survives_log_init(void)
{
    nkv_flash_ops_t old = nkv_port_log_ops();
    old.base            = NKV_FLASH_BASE;
    old.sector_count    = 4;
    TEST_ASSERT_EQUAL_INT(NKV_OK, nkv_internal_init(&old));
    TEST_ASSERT_EQUAL_INT(NKV_OK, nkv_scan());
    write_through_two_sectors();
    TEST_ASSERT_EQUAL_UINT8(2, nkv_get_instance()->active_sector);

    nkv_flash_ops_t log = nkv_port_log_ops();
    TEST_ASSERT_EQUAL_INT(NKV_ERR_INVALID, nlog_init(&log));
    TEST_ASSERT_EQUAL_INT(NKV_OK, nkv_internal_init(&old));
    TEST_ASSERT_EQUAL_INT(NKV_OK, nkv_scan());
    check_latest_value();
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_partition_isolation);
    RUN_TEST(test_old_four_sector_kv_survives_log_init);
    return UNITY_END();
}
