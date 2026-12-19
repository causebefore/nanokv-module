/**
 * @file NanoKV_port_test.c
 * @brief 通过实际移植层入口验证各类 Flash 分区、双向自动换区和逐扇区半擦除恢复。
 */

#include "NanoKV_port.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define AREA_SECTORS (NKV_SECTOR_COUNT / 2u)
#define AREA_SIZE    (AREA_SECTORS * NKV_SECTOR_SIZE)
#define AREA_MASK    ((1u << AREA_SECTORS) - 1u)

static uint8_t        g_flash[2u * AREA_SIZE];
static uint32_t       g_written, g_erased, g_crossings;
static uint32_t       g_cut_sector = UINT32_MAX;
static uint32_t       g_reads, g_changed, g_invalid, g_cuts;
static uint32_t       g_notices;
static nkv_job_type_t g_type;
static nkv_err_t      g_result;

#define TEST_ASSERT(expr)                                                                                              \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(expr))                                                                                                   \
        {                                                                                                              \
            printf("[FAIL] line %d: %s\n", __LINE__, #expr);                                                           \
            return 1;                                                                                                  \
        }                                                                                                              \
    }                                                                                                                  \
    while (0)

static uint8_t in_range(uint32_t offset, uint32_t len)
{
    return offset < sizeof(g_flash) && len && len <= sizeof(g_flash) - offset;
}

int nkv_port_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    uint32_t offset = addr - NKV_FLASH_BASE;
    g_reads++;
    if (!in_range(offset, len))
    {
        g_invalid++;
        return -1;
    }
    memcpy(buf, g_flash + offset, len);
    return 0;
}

int nkv_port_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    uint32_t offset = addr - NKV_FLASH_BASE;
    g_changed++;
    if (!in_range(offset, len) || addr % NKV_FLASH_ALIGN || len % NKV_FLASH_ALIGN ||
        offset / AREA_SIZE != (offset + len - 1) / AREA_SIZE)
    {
        g_invalid++;
        return -1;
    }
    for (uint32_t i = 0; i < len; i++)
    {
        if ((g_flash[offset + i] & buf[i]) != buf[i])
        {
            g_invalid++;
            return -1;
        }
    }
    uint32_t first = offset / NKV_SECTOR_SIZE;
    uint32_t last  = (offset + len - 1) / NKV_SECTOR_SIZE;
    g_crossings += first != last;
    g_written |= (1u << first) | (1u << last);
    memcpy(g_flash + offset, buf, len);
    return 0;
}

int nkv_port_erase(uint32_t addr)
{
    uint32_t offset = addr - NKV_FLASH_BASE;
    g_changed++;
    if (!in_range(offset, NKV_SECTOR_SIZE) || offset % NKV_SECTOR_SIZE)
    {
        g_invalid++;
        return -1;
    }
    uint32_t sector = offset / NKV_SECTOR_SIZE;
    if (g_erased & (1u << sector))
    {
        g_invalid++;
        return -1;
    }
    g_erased |= 1u << sector;
    if (sector == g_cut_sector)
    {
        memset(g_flash + offset, 0xff, NKV_SECTOR_SIZE / 2u);
        g_cut_sector = UINT32_MAX;
        g_cuts++;
        return -1;
    }
    memset(g_flash + offset, 0xff, NKV_SECTOR_SIZE);
    return 0;
}

static void on_complete(nkv_job_type_t type, nkv_err_t result)
{
    g_notices++;
    g_type   = type;
    g_result = result;
}

static uint8_t finish(nkv_job_type_t type, nkv_err_t result)
{
    for (uint32_t step = 0; nkv_is_busy() && step < sizeof(g_flash); step++)
    {
        uint32_t before = g_changed;
        nkv_task();
        if (g_changed - before > 1 || (nkv_is_busy() && g_notices))
        {
            return 0;
        }
    }
    uint8_t ok = !nkv_is_busy() && g_notices == 1 && g_type == type && g_result == result &&
                 nkv_get_job_result() == result && !g_invalid;
    g_notices  = 0;
    return ok;
}

static uint8_t check_data(const uint8_t* expected, uint8_t len)
{
    uint8_t  data[NKV_MAX_VALUE_LEN], size;
    uint32_t value;
    return nkv_get_u32("cold", &value) == NKV_OK && value == 42 && nkv_get_u32("gone", &value) == NKV_ERR_NOT_FOUND &&
           nkv_get("hot", data, sizeof(data), &size) == NKV_OK && size == len && !memcmp(data, expected, len);
}

int main(void)
{
    printf("Platform base=0x%08" PRIx32 ", %u x %u B, align=%u\n",
           (uint32_t) NKV_FLASH_BASE,
           (unsigned) NKV_SECTOR_COUNT,
           (unsigned) NKV_SECTOR_SIZE,
           (unsigned) NKV_FLASH_ALIGN);
    memset(g_flash, 0xff, sizeof(g_flash));
    nkv_set_job_callback(on_complete);
    TEST_ASSERT(nkv_init_async() == NKV_OK && !g_reads && !g_changed);
    TEST_ASSERT(nkv_init() == NKV_ERR_BUSY && nkv_init_async() == NKV_ERR_BUSY);
    TEST_ASSERT(finish(NKV_JOB_INIT, NKV_OK) && nkv_is_ready());
    const nkv_flash_ops_t* ops = &nkv_get_instance()->flash;
    TEST_ASSERT(ops->base == NKV_FLASH_BASE && ops->sector_count == NKV_SECTOR_COUNT &&
                ops->sector_size == NKV_SECTOR_SIZE && ops->align == NKV_FLASH_ALIGN);
    TEST_ASSERT(nkv_set_u32("cold", 42) == NKV_OK && nkv_set_u32("gone", 7) == NKV_OK && nkv_del("gone") == NKV_OK);
    nkv_stats_t stats;
    nkv_get_stats(&stats);
    TEST_ASSERT(stats.total_bytes == AREA_SIZE && stats.active_sector == 0 && !g_erased && !g_notices);

    uint8_t  payload[210]; /* 对齐后不能整除扇区，确保覆盖跨界读写。 */
    uint32_t serial = 0;
    for (uint32_t round = 0; round < 2; round++)
    {
        uint32_t source = round * AREA_SECTORS;
        uint32_t target = AREA_SECTORS - source;
        uint32_t seq    = stats.sector_seq;
        g_erased        = 0;
        for (uint32_t i = 0; i < AREA_SIZE / sizeof(payload) + 2 && stats.active_sector == source; i++)
        {
            serial++;
            memset(payload, (uint8_t) serial, sizeof(payload));
            memcpy(payload, &serial, sizeof(serial));
            TEST_ASSERT(nkv_set_async("hot", payload, sizeof(payload)) == NKV_OK && finish(NKV_JOB_SET, NKV_OK));
            nkv_get_stats(&stats);
        }
        TEST_ASSERT(stats.active_sector == target && stats.sector_seq == seq + 1 && stats.garbage_bytes);
        TEST_ASSERT(g_erased == (AREA_MASK << target) && check_data(payload, sizeof(payload)));
        TEST_ASSERT(nkv_init() == NKV_OK && !g_notices && check_data(payload, sizeof(payload)));

        /* 每次让备用区的下一扇区只擦除一半，重启后必须仍选已提交区。 */
        for (uint32_t i = 0; i < AREA_SECTORS; i++)
        {
            g_erased     = 0;
            g_cut_sector = source + i;
            TEST_ASSERT(nkv_gc_request() == NKV_OK && finish(NKV_JOB_GC, NKV_ERR_FLASH));
            TEST_ASSERT(g_cut_sector == UINT32_MAX && g_erased == (((1u << (i + 1)) - 1u) << source));
            TEST_ASSERT(nkv_init_async() == NKV_OK && finish(NKV_JOB_INIT, NKV_OK));
            nkv_get_stats(&stats);
            TEST_ASSERT(stats.active_sector == target && stats.sector_seq == seq + 1 &&
                        check_data(payload, sizeof(payload)));
        }
    }
    g_erased = 0;
    TEST_ASSERT(nkv_gc_request() == NKV_OK && finish(NKV_JOB_GC, NKV_OK));
    TEST_ASSERT(g_erased == (AREA_MASK << AREA_SECTORS) && nkv_init() == NKV_OK &&
                check_data(payload, sizeof(payload)));
    TEST_ASSERT(nkv_gc_request() == NKV_GC_NOT_NEEDED && !g_invalid && !g_notices);
    TEST_ASSERT(g_written == (1u << NKV_SECTOR_COUNT) - 1u && g_cuts == NKV_SECTOR_COUNT);
    TEST_ASSERT(AREA_SECTORS == 1 || g_crossings > 0);
    printf("[PASS] writes=%" PRIu32 ", sector cuts=%" PRIu32 ", crossings=%" PRIu32 "\n", serial, g_cuts, g_crossings);
    return 0;
}
