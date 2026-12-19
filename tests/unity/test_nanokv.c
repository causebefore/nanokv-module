/**
 * @file test_nanokv.c
 * @brief NanoKV 模块 Unity 单元测试
 * @details 覆盖全部公有 API 的正常路径、边界值、空指针、错误码等测试类别。
 *          使用内存模拟 4 个 4KB Flash 扇区，NOR Flash 1→0 写入语义。
 */

#include "NanoKV.h"
#include "unity.h"

#include <stdint.h>
#include <string.h>

/* ==================== Flash 模拟层 ==================== */

#define TEST_SECTOR_SIZE  (4U * 1024U)
#define TEST_SECTOR_COUNT 4U
#define TEST_FLASH_SIZE   (TEST_SECTOR_SIZE * TEST_SECTOR_COUNT)

static uint8_t  g_flash[TEST_FLASH_SIZE];
static uint32_t g_flash_write_count   = 0;
static uint32_t g_flash_erase_count   = 0;
static int32_t  g_flash_write_fail_at = -1; /* >0 时第 N 次写入返回失败 */
static int32_t  g_flash_erase_fail_at = -1;

static int mock_flash_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    if (addr >= TEST_FLASH_SIZE || len > TEST_FLASH_SIZE - addr)
        return -1;
    memcpy(buf, &g_flash[addr], len);
    return 0;
}

/* NOR Flash：只能 1→0，使用 AND 操作 */
static int mock_flash_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    if (addr >= TEST_FLASH_SIZE || len > TEST_FLASH_SIZE - addr)
        return -1;

    g_flash_write_count++;

    if (g_flash_write_fail_at > 0)
    {
        g_flash_write_fail_at--;
        if (g_flash_write_fail_at == 0)
        {
            g_flash_write_fail_at = -1;
            return -1;
        }
    }

    for (uint32_t i = 0; i < len; i++)
        g_flash[addr + i] &= buf[i];

    return 0;
}

static int mock_flash_erase(uint32_t addr)
{
    if (addr >= TEST_FLASH_SIZE)
        return -1;

    g_flash_erase_count++;

    if (g_flash_erase_fail_at > 0)
    {
        g_flash_erase_fail_at--;
        if (g_flash_erase_fail_at == 0)
        {
            g_flash_erase_fail_at = -1;
            return -1;
        }
    }

    uint32_t base = (addr / TEST_SECTOR_SIZE) * TEST_SECTOR_SIZE;
    memset(&g_flash[base], 0xFF, TEST_SECTOR_SIZE);
    return 0;
}

/* ==================== 辅助函数 ==================== */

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

/* 完整初始化（init + scan），每个测试前调用 */
static nkv_err_t reinit_nkv(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    nkv_err_t err = nkv_internal_init(&ops);
    if (err != NKV_OK)
        return err;
    return nkv_scan();
}

static void flash_fault_reset(void)
{
    g_flash_write_fail_at = -1;
    g_flash_erase_fail_at = -1;
}

/* ==================== 测试夹具 ==================== */

void setUp(void)
{
    memset(g_flash, 0xFF, TEST_FLASH_SIZE);
    g_flash_write_count = 0;
    g_flash_erase_count = 0;
    flash_fault_reset();
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());
}

void tearDown(void)
{
    flash_fault_reset();
}

/* ===================================================================
 *  nkv_internal_init 测试
 * =================================================================== */

/* 正常路径：合法参数初始化成功 */
void test_NanoKV_InternalInit_ValidOps(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_internal_init(&ops));
}

/* 空指针：ops 为 NULL */
void test_NanoKV_InternalInit_NullOps(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(NULL));
}

/* 空指针：read 回调为 NULL */
void test_NanoKV_InternalInit_NullReadCallback(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.read = NULL;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(&ops));
}

/* 空指针：write 回调为 NULL */
void test_NanoKV_InternalInit_NullWriteCallback(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.write = NULL;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(&ops));
}

/* 空指针：erase 回调为 NULL */
void test_NanoKV_InternalInit_NullEraseCallback(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.erase = NULL;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(&ops));
}

/* 边界值：扇区数量 < 2 */
void test_NanoKV_InternalInit_SectorCountTooSmall(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.sector_count = 1;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(&ops));
}

/* 边界值：扇区数量超过最大值 */
void test_NanoKV_InternalInit_SectorCountTooLarge(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.sector_count = NKV_MAX_TRACKED_SECTORS + 2;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(&ops));
}

/* 双区需要等量的物理扇区。 */
void test_NanoKV_InternalInit_OddSectorCount(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.sector_count = 3;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(&ops));
}

/* 边界值：对齐值为 0 */
void test_NanoKV_InternalInit_AlignZero(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.align = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(&ops));
}

/* 边界值：对齐值非 2 的幂 */
void test_NanoKV_InternalInit_AlignNotPowerOfTwo(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.align = 3;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(&ops));
}

/* 边界值：对齐值 > 32 */
void test_NanoKV_InternalInit_AlignTooLarge(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    ops.align = 64;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_internal_init(&ops));
}

/* ===================================================================
 *  nkv_scan 测试
 * =================================================================== */

/* 正常路径：格式化后 scan 成功 */
void test_NanoKV_Scan_AfterFormat(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_format());
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());
    nkv_instance_t* inst = nkv_get_instance();
    TEST_ASSERT_EQUAL_UINT8(1, inst->initialized);
}

/* 空片只需建区，不应额外擦除。 */
void test_NanoKV_Scan_BlankFlash(void)
{
    memset(g_flash, 0xFF, TEST_FLASH_SIZE);
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_internal_init(&ops));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_scan());
    TEST_ASSERT_EQUAL_UINT32(0, g_flash_erase_count);
}

/* 掉电恢复：写入数据后重装载 */
void test_NanoKV_Scan_RecoverAfterReboot(void)
{
    uint32_t val = 0x12345678;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("reboot", &val, sizeof(val)));

    /* 模拟掉电重启：重新 init + scan，不清 Flash */
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_internal_init(&ops));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_scan());

    uint32_t read_val = 0;
    uint8_t  len      = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("reboot", &read_val, sizeof(read_val), &len));
    TEST_ASSERT_EQUAL_UINT32(0x12345678, read_val);
    TEST_ASSERT_EQUAL_UINT8(4, len);
}

/* ===================================================================
 *  nkv_format 测试
 * =================================================================== */

/* 正常路径：格式化后存储为空 */
void test_NanoKV_Format_ClearsStorage(void)
{
    uint32_t val = 100;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("key1", &val, sizeof(val)));

    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_format());
    TEST_ASSERT_EQUAL_UINT8(0, nkv_exists("key1"));
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_NOT_FOUND, nkv_get_u32("key1", &val));
}

/* 格式化后第一个扇区有效 */
void test_NanoKV_Format_FirstSectorValid(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_format());
    TEST_ASSERT_EQUAL_UINT8(1, nkv_is_sector_valid(0));
}

/* ===================================================================
 *  nkv_set 测试
 * =================================================================== */

/* 正常路径：写入 uint32_t */
void test_NanoKV_Set_Uint32Value(void)
{
    uint32_t val = 42;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("answer", &val, sizeof(val)));
    TEST_ASSERT_EQUAL_UINT8(1, nkv_exists("answer"));
}

/* 正常路径：写入字符串 */
void test_NanoKV_Set_StringValue(void)
{
    const char* str = "hello";
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("msg", str, 5));
}

/* 正常路径：写入单字节 */
void test_NanoKV_Set_SingleByte(void)
{
    uint8_t val = 0xAB;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("byte", &val, 1));

    uint8_t read_val = 0;
    uint8_t len      = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("byte", &read_val, sizeof(read_val), &len));
    TEST_ASSERT_EQUAL_UINT8(0xAB, read_val);
    TEST_ASSERT_EQUAL_UINT8(1, len);
}

/* 正常路径：更新已有键 */
void test_NanoKV_Set_UpdateExistingKey(void)
{
    uint32_t val1 = 10;
    uint32_t val2 = 20;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("count", &val1, sizeof(val1)));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("count", &val2, sizeof(val2)));

    uint32_t read_val = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("count", &read_val, sizeof(read_val), NULL));
    TEST_ASSERT_EQUAL_UINT32(20, read_val);
}

/* 正常路径：写入多个不同键 */
void test_NanoKV_Set_MultipleKeys(void)
{
    uint32_t v1 = 1, v2 = 2, v3 = 3;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("k1", &v1, sizeof(v1)));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("k2", &v2, sizeof(v2)));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("k3", &v3, sizeof(v3)));

    uint32_t rv = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("k1", &rv, sizeof(rv), NULL));
    TEST_ASSERT_EQUAL_UINT32(1, rv);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("k2", &rv, sizeof(rv), NULL));
    TEST_ASSERT_EQUAL_UINT32(2, rv);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("k3", &rv, sizeof(rv), NULL));
    TEST_ASSERT_EQUAL_UINT32(3, rv);
}

/* 边界值：value 长度为最大值 NKV_MAX_VALUE_LEN */
void test_NanoKV_Set_MaxValueLength(void)
{
    uint8_t big_val[NKV_MAX_VALUE_LEN];
    memset(big_val, 0xAA, sizeof(big_val));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("big", big_val, NKV_MAX_VALUE_LEN));

    uint8_t read_buf[NKV_MAX_VALUE_LEN];
    uint8_t len = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("big", read_buf, sizeof(read_buf), &len));
    TEST_ASSERT_EQUAL_UINT8(NKV_MAX_VALUE_LEN, len);
    TEST_ASSERT_EQUAL_MEMORY(big_val, read_buf, NKV_MAX_VALUE_LEN);
}

/* 边界值：键长度为 NKV_MAX_KEY_LEN - 1（最大合法长度） */
void test_NanoKV_Set_MaxKeyLength(void)
{
    /* key_len < NKV_MAX_KEY_LEN 才合法（strlen 结果不含 '\0'） */
    char key[NKV_MAX_KEY_LEN];
    memset(key, 'A', NKV_MAX_KEY_LEN - 1);
    key[NKV_MAX_KEY_LEN - 1] = '\0';

    uint32_t val = 99;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set(key, &val, sizeof(val)));
    TEST_ASSERT_EQUAL_UINT8(1, nkv_exists(key));
}

/* 边界值：键长度 == NKV_MAX_KEY_LEN（超出限制） */
void test_NanoKV_Set_KeyTooLong(void)
{
    char key[NKV_MAX_KEY_LEN + 1];
    memset(key, 'B', NKV_MAX_KEY_LEN);
    key[NKV_MAX_KEY_LEN] = '\0';

    uint32_t val = 1;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_set(key, &val, sizeof(val)));
}

/* 错误码：NULL key */
void test_NanoKV_Set_NullKey(void)
{
    uint32_t val = 1;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_set(NULL, &val, sizeof(val)));
}

/* 错误码：len > 0 但 value 为 NULL */
void test_NanoKV_Set_NullValueWithNonZeroLen(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_set("key", NULL, 4));
}

/* len 是 uint8_t，按当前配置验证可传入的最大长度。 */
void test_NanoKV_Set_Uint8LengthLimit(void)
{
    uint8_t buf[UINT8_MAX] = {0};
#if NKV_MAX_VALUE_LEN < UINT8_MAX
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_set("max", buf, sizeof(buf)));
#else
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("max", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());
    uint8_t len = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("max", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT8(UINT8_MAX, len);
#endif
}

/* 256 字节的长度窄化为 uint8_t 会变成 0，不能误删原值。 */
void test_NanoKV_Set_StringLengthOverflow(void)
{
    char value[UINT8_MAX + 2];
    memset(value, 'x', sizeof(value) - 1);
    value[sizeof(value) - 1] = '\0';
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set_u32("limit", 42));
    uint32_t writes = g_flash_write_count;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_set_str("limit", value));
    TEST_ASSERT_EQUAL_UINT32(writes, g_flash_write_count);
    uint32_t saved = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get_u32("limit", &saved));
    TEST_ASSERT_EQUAL_UINT32(42, saved);
}

/* 错误码：未初始化时调用 */
void test_NanoKV_Set_BeforeInit(void)
{
    /* 重新 init 但不 scan，initialized 为 0 */
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_internal_init(&ops));
    /* 不调用 nkv_scan，此时 initialized == 0 */

    uint32_t val = 1;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_set("key", &val, sizeof(val)));
}

/* ===================================================================
 *  nkv_get 测试
 * =================================================================== */

/* 正常路径：读取已存在的键 */
void test_NanoKV_Get_ExistingKey(void)
{
    uint32_t val = 0xDEADBEEF;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("magic", &val, sizeof(val)));

    uint32_t read_val = 0;
    uint8_t  len      = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("magic", &read_val, sizeof(read_val), &len));
    TEST_ASSERT_EQUAL_HEX32(0xDEADBEEF, read_val);
    TEST_ASSERT_EQUAL_UINT8(4, len);
}

/* 正常路径：out_len 为 NULL 时不崩溃 */
void test_NanoKV_Get_NullOutLen(void)
{
    uint32_t val = 55;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("outlen", &val, sizeof(val)));

    uint32_t read_val = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("outlen", &read_val, sizeof(read_val), NULL));
    TEST_ASSERT_EQUAL_UINT32(55, read_val);
}

/* 边界值：缓冲区小于实际值 → 截断读取 */
void test_NanoKV_Get_BufferSmallerThanValue(void)
{
    uint32_t val = 0x11223344;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("trunc", &val, sizeof(val)));

    uint8_t small_buf[2] = {0};
    uint8_t len          = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("trunc", small_buf, sizeof(small_buf), &len));
    TEST_ASSERT_EQUAL_UINT8(2, len);
    TEST_ASSERT_EQUAL_MEMORY(&val, small_buf, sizeof(small_buf));
}

/* 错误码：键不存在 */
void test_NanoKV_Get_KeyNotFound(void)
{
    uint32_t buf = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_NOT_FOUND, nkv_get("ghost", &buf, sizeof(buf), NULL));
}

/* 错误码：NULL key */
void test_NanoKV_Get_NullKey(void)
{
    uint32_t buf = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_get(NULL, &buf, sizeof(buf), NULL));
}

/* 错误码：NULL buf */
void test_NanoKV_Get_NullBuf(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_get("key", NULL, 4, NULL));
}

/* 错误码：未初始化 */
void test_NanoKV_Get_BeforeInit(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_internal_init(&ops));

    uint32_t buf = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_get("key", &buf, sizeof(buf), NULL));
}

/* 删除后读取返回 NOT_FOUND */
void test_NanoKV_Get_AfterDelete(void)
{
    uint32_t val = 77;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("gone", &val, sizeof(val)));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_del("gone"));

    uint32_t buf = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_NOT_FOUND, nkv_get("gone", &buf, sizeof(buf), NULL));
}

/* ===================================================================
 *  nkv_del 测试
 * =================================================================== */

/* 正常路径：删除已有键 */
void test_NanoKV_Del_ExistingKey(void)
{
    uint32_t val = 1;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("delme", &val, sizeof(val)));
    TEST_ASSERT_EQUAL_UINT8(1, nkv_exists("delme"));

    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_del("delme"));
    TEST_ASSERT_EQUAL_UINT8(0, nkv_exists("delme"));
}

/* 正常路径：删除不存在的键（写入 val_len=0 墓碑，不应报错） */
void test_NanoKV_Del_NonExistingKey(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_del("nokey"));
}

/* 错误码：NULL key */
void test_NanoKV_Del_NullKey(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_del(NULL));
}

/* ===================================================================
 *  nkv_exists 测试
 * =================================================================== */

/* 键存在 */
void test_NanoKV_Exists_KeyPresent(void)
{
    uint32_t val = 1;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("ex", &val, sizeof(val)));
    TEST_ASSERT_EQUAL_UINT8(1, nkv_exists("ex"));
}

/* 键不存在 */
void test_NanoKV_Exists_KeyAbsent(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, nkv_exists("nope"));
}

/* NULL key → 返回 0 */
void test_NanoKV_Exists_NullKey(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, nkv_exists(NULL));
}

/* 未初始化 → 返回 0 */
void test_NanoKV_Exists_BeforeInit(void)
{
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_internal_init(&ops));

    TEST_ASSERT_EQUAL_UINT8(0, nkv_exists("key"));
}

/* ===================================================================
 *  nkv_get_usage 测试
 * =================================================================== */

/* 正常路径 */
void test_NanoKV_GetUsage_BasicCheck(void)
{
    uint32_t used = 0, total = 0;
    nkv_get_usage(&used, &total);
    TEST_ASSERT_EQUAL_UINT32(TEST_FLASH_SIZE / 2, total); /* 备用区不计入可用容量 */
    TEST_ASSERT_EQUAL_UINT32(NKV_AREA_HDR_SIZE, used);
}

/* 写入后使用量增长 */
void test_NanoKV_GetUsage_IncreasesAfterWrite(void)
{
    uint32_t used_before = 0, used_after = 0, total = 0;
    nkv_get_usage(&used_before, &total);

    uint32_t val    = 1;
    uint32_t writes = g_flash_write_count;
    uint32_t erases = g_flash_erase_count;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("usage", &val, sizeof(val)));
    TEST_ASSERT_GREATER_THAN_UINT32(writes, g_flash_write_count);
    TEST_ASSERT_EQUAL_UINT32(erases, g_flash_erase_count);
    nkv_get_usage(&used_after, NULL);

    TEST_ASSERT_EQUAL_UINT32(used_before + nkv_record_size(5, sizeof(val)), used_after);
}

/* NULL 参数安全传入 */
void test_NanoKV_GetUsage_NullParams(void)
{
    nkv_get_usage(NULL, NULL); /* 不应崩溃 */
    TEST_PASS();
}

/* ===================================================================
 *  nkv_is_sector_valid 测试
 * =================================================================== */

/* 活动区中的所有扇区均为有效。 */
void test_NanoKV_IsSectorValid_ActiveSector(void)
{
    for (uint8_t i = 0; i < TEST_SECTOR_COUNT / 2; i++)
    {
        TEST_ASSERT_EQUAL_UINT8(1, nkv_is_sector_valid(i));
    }
}

/* 备用区不计入当前有效扇区。 */
void test_NanoKV_IsSectorValid_BlankSector(void)
{
    for (uint8_t i = TEST_SECTOR_COUNT / 2; i < TEST_SECTOR_COUNT; i++)
    {
        TEST_ASSERT_EQUAL_UINT8(0, nkv_is_sector_valid(i));
    }
}

/* ===================================================================
 *  默认值 API 测试
 * =================================================================== */

/* 默认值表 */
static uint32_t s_def_brightness = 50;
static uint32_t s_def_volume     = 70;
static uint8_t  s_def_mode       = 1;

static const nkv_default_t s_test_defaults[] = {
    {.key = "bright", .value = &s_def_brightness, .len = sizeof(s_def_brightness)},
    {.key = "volume", .value = &s_def_volume,     .len = sizeof(s_def_volume)    },
    {.key = "mode",   .value = &s_def_mode,       .len = sizeof(s_def_mode)      },
};
#define TEST_DEFAULT_COUNT (sizeof(s_test_defaults) / sizeof(s_test_defaults[0]))

/* nkv_find_default：查找已注册的默认值 */
void test_NanoKV_FindDefault_Exists(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);
    const nkv_default_t* d = nkv_find_default("bright");
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_UINT8(sizeof(uint32_t), d->len);
}

/* nkv_find_default：查找不存在的键 returned NULL */
void test_NanoKV_FindDefault_NotExists(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);
    TEST_ASSERT_NULL(nkv_find_default("nonexist"));
}

/* nkv_find_default：NULL key */
void test_NanoKV_FindDefault_NullKey(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);
    TEST_ASSERT_NULL(nkv_find_default(NULL));
}

/* nkv_find_default：未注册默认值表 */
void test_NanoKV_FindDefault_NoDefaults(void)
{
    /* setUp 后没有调用 nkv_set_defaults，defaults 为 NULL */
    TEST_ASSERT_NULL(nkv_find_default("bright"));
}

/* nkv_get_default：Flash 中有值时优先返回 Flash 值 */
void test_NanoKV_GetDefault_FlashValuePriority(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);

    /* 手动写入与默认值不同的值 */
    uint32_t custom_val = 99;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("bright", &custom_val, sizeof(custom_val)));

    uint32_t read_val = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get_default("bright", &read_val, sizeof(read_val), NULL));
    TEST_ASSERT_EQUAL_UINT32(99, read_val);
}

/* nkv_get_default：Flash 中无值时回退到默认值 */
void test_NanoKV_GetDefault_FallbackToDefault(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);

    /* "mode" 可能被 sync 写入了，先删除它 */
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_del("mode"));
    TEST_ASSERT_FALSE(nkv_exists("mode"));

    uint8_t read_val = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get_default("mode", &read_val, sizeof(read_val), NULL));
    TEST_ASSERT_EQUAL_UINT8(1, read_val);
}

/* nkv_get_default：键既不在 Flash 也不在默认值表 */
void test_NanoKV_GetDefault_NotFoundAnywhere(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);
    uint32_t buf = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_NOT_FOUND, nkv_get_default("ghost", &buf, sizeof(buf), NULL));
}

/* nkv_get_default：NULL 参数 */
void test_NanoKV_GetDefault_NullParams(void)
{
    uint32_t buf = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_get_default(NULL, &buf, sizeof(buf), NULL));
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_get_default("key", NULL, 4, NULL));
}

/* nkv_reset_key：重置到默认值 */
void test_NanoKV_ResetKey_RestoresDefault(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);

    /* 修改值 */
    uint32_t custom = 123;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("volume", &custom, sizeof(custom)));

    /* 重置 */
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_reset_key("volume"));

    uint32_t read_val = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("volume", &read_val, sizeof(read_val), NULL));
    TEST_ASSERT_EQUAL_UINT32(70, read_val);
}

/* nkv_reset_key：键不在默认值表中 */
void test_NanoKV_ResetKey_KeyNotInDefaults(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_NOT_FOUND, nkv_reset_key("unknown"));
}

/* nkv_reset_key：NULL key */
void test_NanoKV_ResetKey_NullKey(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_reset_key(NULL));
}

/* nkv_reset_all：全部重置 */
void test_NanoKV_ResetAll_RestoresAllDefaults(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);

    /* 修改所有值 */
    uint32_t v1 = 0, v2 = 0;
    uint8_t  v3 = 0;
    v1          = 111;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("bright", &v1, sizeof(v1)));
    v2 = 222;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("volume", &v2, sizeof(v2)));
    v3 = 9;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("mode", &v3, sizeof(v3)));

    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_reset_all());

    uint32_t rv = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("bright", &rv, sizeof(rv), NULL));
    TEST_ASSERT_EQUAL_UINT32(50, rv);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("volume", &rv, sizeof(rv), NULL));
    TEST_ASSERT_EQUAL_UINT32(70, rv);
    uint8_t rm = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("mode", &rm, sizeof(rm), NULL));
    TEST_ASSERT_EQUAL_UINT8(1, rm);
}

/* nkv_reset_all：未设置默认值表 */
void test_NanoKV_ResetAll_NoDefaults(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_reset_all());
}

/* ===================================================================
 *  缓存 API 测试
 * =================================================================== */

#if NKV_CACHE_ENABLE

/* 写入后读取命中缓存 */
void test_NanoKV_Cache_HitAfterSet(void)
{
    nkv_cache_clear();

    uint32_t val = 42;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("cached", &val, sizeof(val)));

    /* set 已更新缓存，第一次 get 就应命中。 */
    uint32_t read_val = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("cached", &read_val, sizeof(read_val), NULL));
    TEST_ASSERT_EQUAL_UINT32(val, read_val);

    nkv_cache_stats_t stats;
    nkv_cache_stats(&stats);
    TEST_ASSERT_GREATER_THAN_UINT32(0, stats.hit_count);
}

/* cache_clear 清空缓存 */
void test_NanoKV_Cache_ClearResetsStats(void)
{
    uint32_t val = 1;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("cc", &val, sizeof(val)));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("cc", &val, sizeof(val), NULL));

    nkv_cache_clear();

    nkv_cache_stats_t stats;
    nkv_cache_stats(&stats);
    TEST_ASSERT_EQUAL_UINT32(0, stats.hit_count);
    TEST_ASSERT_EQUAL_UINT32(0, stats.miss_count);
}

/* cache_stats NULL 参数安全 */
void test_NanoKV_Cache_StatsNullParam(void)
{
    nkv_cache_stats(NULL); /* 不应崩溃 */
    TEST_PASS();
}

/* 删除键后缓存失效 */
void test_NanoKV_Cache_InvalidatedAfterDel(void)
{
    nkv_cache_clear();

    uint32_t val = 88;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("deljc", &val, sizeof(val)));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_del("deljc"));

    /* 删除后 get 应返回 NOT_FOUND（即使之前缓存了） */
    uint32_t buf = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_NOT_FOUND, nkv_get("deljc", &buf, sizeof(buf), NULL));
}

#endif /* NKV_CACHE_ENABLE */

/* ===================================================================
 *  增量 GC 测试
 * =================================================================== */

#if NKV_INCREMENTAL_GC

/* GC 初始状态：未激活 */
void test_NanoKV_GC_InitiallyInactive(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, nkv_gc_active());
}

/* 手动 GC 步进：空间充足时无 GC 可做 */
void test_NanoKV_GC_StepWhenNotNeeded(void)
{
    uint32_t writes = g_flash_write_count;
    uint32_t erases = g_flash_erase_count;
    TEST_ASSERT_EQUAL_UINT8(0, nkv_gc_step(1));
    TEST_ASSERT_EQUAL_UINT32(writes, g_flash_write_count);
    TEST_ASSERT_EQUAL_UINT32(erases, g_flash_erase_count);
}

/* 大量写入触发 GC 后数据完整 */
void test_NanoKV_GC_DataIntegrityAfterGC(void)
{
    /* 600 条 24 字节记录超过单个活动区的 8 KiB 容量。 */
    char key[] = "g0";
    for (uint32_t i = 0; i < 600; i++)
    {
        key[1] = (char) ('0' + (i % 10));
        TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set_u32(key, i));
    }
    TEST_ASSERT_GREATER_THAN_UINT32(0, nkv_get_instance()->gc_count);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());

    for (uint32_t i = 0; i < 10; i++)
    {
        key[1]      = (char) ('0' + i);
        uint32_t rv = 0;
        TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get_u32(key, &rv));
        TEST_ASSERT_EQUAL_UINT32(590 + i, rv);
    }
}

#endif /* NKV_INCREMENTAL_GC */

/* ===================================================================
 *  掉电恢复 / 状态机测试
 * =================================================================== */

/* 独立的有效与失效标志控制读者可见的版本。 */
void test_NanoKV_StateMachine_WriteUpdateDelete(void)
{
    /* 写入新记录并提交有效标志。 */
    uint32_t val = 123;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("sm", &val, sizeof(val)));
    TEST_ASSERT_EQUAL_UINT8(1, nkv_exists("sm"));

    /* 更新时先提交新值，再标记旧记录已删除。 */
    val = 456;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("sm", &val, sizeof(val)));
    uint32_t rv = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("sm", &rv, sizeof(rv), NULL));
    TEST_ASSERT_EQUAL_UINT32(456, rv);

    /* 删除 */
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_del("sm"));
    TEST_ASSERT_EQUAL_UINT8(0, nkv_exists("sm"));
}

/* ===================================================================
 *  第2层：Record 编解码层测试
 * =================================================================== */

/* 4 字节编程粒度下，块头为 8 字节元数据和两个独立的 4 字节标志。 */
void test_Record_HeaderFields(void)
{
    nkv_instance_t* inst   = nkv_get_instance();
    uint32_t        header = inst->write_offset;
    uint32_t        end    = inst->data_offset;
    uint8_t         val[]  = {1, 2, 3};
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("test", val, sizeof(val)));

    nkv_entry_t entry;
    TEST_ASSERT_EQUAL_UINT32(8, sizeof(entry));
    memcpy(&entry, g_flash + header, sizeof(entry));
    TEST_ASSERT_EQUAL_UINT8(4, entry.key_len);
    TEST_ASSERT_EQUAL_UINT8(3, entry.val_len);
    TEST_ASSERT_EQUAL_UINT32(end - 12, entry.data_offset);
    TEST_ASSERT_EQUAL_UINT32(entry.data_offset, inst->data_offset);
    TEST_ASSERT_EQUAL_UINT32(header + 16, inst->write_offset);
    TEST_ASSERT_EQUAL_UINT32(28, nkv_record_size(4, 3));
    const uint8_t flags[8] = {0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff};
    TEST_ASSERT_EQUAL_MEMORY(flags, g_flash + header + 8, sizeof(flags));
}

/* 相邻记录的数据向低地址排列，不覆盖上一条记录。 */
void test_Record_PayloadContent(void)
{
    nkv_instance_t* inst  = nkv_get_instance();
    uint8_t         val[] = {0xAA, 0xBB, 0xCC};
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("abc", val, sizeof(val)));
    uint32_t first = inst->data_offset;
    TEST_ASSERT_EQUAL_UINT32(TEST_FLASH_SIZE / 2 - 8, first);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("xy", val, sizeof(val)));
    TEST_ASSERT_EQUAL_UINT32(first - 8, inst->data_offset);
    TEST_ASSERT_EQUAL_MEMORY("abc", g_flash + first, 3);
    TEST_ASSERT_EQUAL_MEMORY(val, g_flash + first + 3, 3);
    TEST_ASSERT_EQUAL_MEMORY("xy", g_flash + inst->data_offset, 2);
    TEST_ASSERT_EQUAL_MEMORY(val, g_flash + inst->data_offset + 2, 3);
}

/* 用 123456789 的 CRC16/MODBUS 标准向量检查键和值共同参与校验。 */
void test_Record_CrcRoundtrip(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("123", "456789", 6));
    uint16_t crc;
    memcpy(&crc, g_flash + nkv_get_instance()->data_offset + 9, sizeof(crc));
    TEST_ASSERT_EQUAL_HEX16(0x4B37, crc);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());
    uint8_t value[6], len = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("123", value, sizeof(value), &len));
    TEST_ASSERT_EQUAL_UINT8(sizeof(value), len);
    TEST_ASSERT_EQUAL_MEMORY("456789", value, len);
}

/* 删除先提交带键名的墓碑，再将旧块的失效标志单独置零。 */
void test_Record_Tombstone(void)
{
    nkv_instance_t* inst       = nkv_get_instance();
    uint32_t        old_header = inst->write_offset;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set_u32("del", 42));
    uint32_t header = inst->write_offset;
    uint32_t data   = inst->data_offset;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_del("del"));

    nkv_entry_t entry;
    memcpy(&entry, g_flash + header, sizeof(entry));
    TEST_ASSERT_EQUAL_UINT8(3, entry.key_len);
    TEST_ASSERT_EQUAL_UINT8(0, entry.val_len);
    TEST_ASSERT_EQUAL_UINT32(24, nkv_record_size(3, 0));
    TEST_ASSERT_EQUAL_UINT32(data - 8, entry.data_offset);
    TEST_ASSERT_EQUAL_MEMORY("del", g_flash + entry.data_offset, 3);
    const uint8_t old_flags[8] = {0};
    const uint8_t new_flags[8] = {0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff};
    TEST_ASSERT_EQUAL_MEMORY(old_flags, g_flash + old_header + 8, sizeof(old_flags));
    TEST_ASSERT_EQUAL_MEMORY(new_flags, g_flash + header + 8, sizeof(new_flags));
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());
    uint32_t value;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_NOT_FOUND, nkv_get_u32("del", &value));
}

#if NKV_VERIFY_ON_READ
/* 损坏已提交记录尾部的校验值，读取必须报告 CRC 错误。 */
void test_Record_ReadValue_CorruptedCrc(void)
{
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set_u32("bad", 42));
    uint32_t crc_offset = nkv_get_instance()->data_offset + 3 + sizeof(uint32_t);
    g_flash[crc_offset] ^= 0xff;
    #if NKV_CACHE_ENABLE
    nkv_cache_clear();
    #endif
    uint32_t value;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_CRC, nkv_get_u32("bad", &value));
}
#endif

/* ===================================================================
 *  第3层：存储管理层测试
 * =================================================================== */

/* storage 层：空间耗尽时切换到另一个区 */
void test_Storage_SectorSwitchOnFull(void)
{
    nkv_instance_t* inst           = nkv_get_instance();
    uint8_t         initial_sector = inst->active_sector;
    uint32_t        seq            = inst->sector_seq;
    uint8_t         val[32];
    char            key[] = "s0";
    memset(val, 0x55, sizeof(val));

    for (uint32_t i = 0; i < 200; i++)
    {
        key[1] = (char) ('0' + (i % 10));
        val[0] = (uint8_t) i;
        TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set(key, val, sizeof(val)));
    }

    TEST_ASSERT_EQUAL_UINT8(initial_sector + TEST_SECTOR_COUNT / 2, inst->active_sector);
    TEST_ASSERT_EQUAL_UINT32(seq + 1, inst->sector_seq);
    TEST_ASSERT_EQUAL_UINT32(1, inst->gc_count);
    for (uint8_t i = 0; i < TEST_SECTOR_COUNT; i++)
    {
        TEST_ASSERT_EQUAL_UINT8(i >= TEST_SECTOR_COUNT / 2, nkv_is_sector_valid(i));
    }
}

/* storage 层：GC 后数据仍可读 */
void test_Storage_GcPreservesData(void)
{
    /* 写入 10 个键 */
    uint32_t val;
    char     key[8];
    for (uint32_t i = 0; i < 10; i++)
    {
        val    = i * 100;
        key[0] = 'd';
        key[1] = (char) ('0' + i);
        key[2] = '\0';
        TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set(key, &val, sizeof(val)));
    }

    /* 反复更新制造垃圾，触发 GC */
    uint8_t large[48];
    memset(large, 0xBB, sizeof(large));
    for (uint32_t i = 0; i < 300; i++)
    {
        key[0]   = 'g';
        key[1]   = (char) ('0' + (i % 5));
        key[2]   = '\0';
        large[0] = (uint8_t) i;
        TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set(key, large, sizeof(large)));
    }
    TEST_ASSERT_GREATER_THAN_UINT32(0, nkv_get_instance()->gc_count);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());

    /* 验证原始 10 个键仍可读 */
    for (uint32_t i = 0; i < 10; i++)
    {
        key[0]       = 'd';
        key[1]       = (char) ('0' + i);
        key[2]       = '\0';
        uint32_t rv  = 0;
        uint8_t  len = 0;
        TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get(key, &rv, sizeof(rv), &len));
        TEST_ASSERT_EQUAL_UINT32(i * 100, rv);
    }
}

/* storage 层：对齐保证 */
void test_Storage_AlignmentGuarantee(void)
{
    nkv_instance_t* inst  = nkv_get_instance();
    uint32_t        align = inst->flash.align;

    /* 块头和数据分别对齐，两者之间至少保留一个空白块头。 */
    uint8_t sizes[] = {1, 2, 3, 5, 7, 13, 31};
    for (uint32_t i = 0; i < sizeof(sizes); i++)
    {
        uint8_t val[32];
        memset(val, (uint8_t) i, sizes[i]);
        char key[4] = {'a', (char) ('0' + i), '\0', '\0'};
        TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set(key, val, sizes[i]));
        TEST_ASSERT_EQUAL_UINT32(0, inst->write_offset % align);
        TEST_ASSERT_EQUAL_UINT32(0, inst->data_offset % align);
        TEST_ASSERT_TRUE(inst->write_offset + 16 <= inst->data_offset);
    }
}

/* storage 层：两阶段提交的掉电安全 */
void test_Storage_TwoPhaseCommitSafety(void)
{
    /* 写入一个值 */
    uint32_t val = 999;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("safe", &val, sizeof(val)));

    /* 模拟写入块头时掉电。 */
    g_flash_write_fail_at = 1;
    uint32_t val2         = 888;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_FLASH, nkv_set("safe", &val2, sizeof(val2)));
    TEST_ASSERT_EQUAL_INT32(-1, g_flash_write_fail_at);
    flash_fault_reset();

    /* 掉电后重启 */
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());

    /* 原始值应仍然有效 */
    uint32_t rv = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("safe", &rv, sizeof(rv), NULL));
    TEST_ASSERT_EQUAL_UINT32(999, rv);
}

/* Flash 写入失败时返回错误 */
void test_NanoKV_FlashWriteFail_ReturnsError(void)
{
    g_flash_write_fail_at = 3; /* 头和数据已写入，提交有效标志失败。 */

    uint32_t val = 1;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_FLASH, nkv_set("fail", &val, sizeof(val)));
    TEST_ASSERT_EQUAL_INT32(-1, g_flash_write_fail_at);
    flash_fault_reset();
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_NOT_FOUND, nkv_get_u32("fail", &val));
}

/* ===================================================================
 *  nkv_get_instance 测试
 * =================================================================== */

void test_NanoKV_GetInstance_NotNull(void)
{
    TEST_ASSERT_NOT_NULL(nkv_get_instance());
}

void test_NanoKV_GetInstance_Initialized(void)
{
    nkv_instance_t* inst = nkv_get_instance();
    TEST_ASSERT_EQUAL_UINT8(1, inst->initialized);
}

/* ===================================================================
 *  综合场景测试
 * =================================================================== */

/* 写入 → 重启 → 更新 → 重启 → 读取 */
void test_NanoKV_Integration_WriteRebootUpdateReboot(void)
{
    uint32_t val = 100;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("persist", &val, sizeof(val)));

    /* 第一次"重启" */
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());
    uint32_t rv = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("persist", &rv, sizeof(rv), NULL));
    TEST_ASSERT_EQUAL_UINT32(100, rv);

    /* 更新 */
    val = 200;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("persist", &val, sizeof(val)));

    /* 第二次"重启" */
    TEST_ASSERT_EQUAL_INT32(NKV_OK, reinit_nkv());
    rv = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("persist", &rv, sizeof(rv), NULL));
    TEST_ASSERT_EQUAL_UINT32(200, rv);
}

/* 反复读写不同类型数据 */
void test_NanoKV_Integration_MixedDataTypes(void)
{
    /* uint8_t */
    uint8_t u8 = 0xFF;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("u8", &u8, sizeof(u8)));

    /* uint16_t */
    uint16_t u16 = 0x1234;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("u16", &u16, sizeof(u16)));

    /* uint32_t */
    uint32_t u32 = 0xAABBCCDD;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("u32", &u32, sizeof(u32)));

    /* 数组 */
    uint8_t arr[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("arr", arr, sizeof(arr)));

    /* 逐一读取验证 */
    uint8_t rv8 = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("u8", &rv8, sizeof(rv8), NULL));
    TEST_ASSERT_EQUAL_UINT8(0xFF, rv8);

    uint16_t rv16 = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("u16", &rv16, sizeof(rv16), NULL));
    TEST_ASSERT_EQUAL_HEX16(0x1234, rv16);

    uint32_t rv32 = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("u32", &rv32, sizeof(rv32), NULL));
    TEST_ASSERT_EQUAL_HEX32(0xAABBCCDD, rv32);

    uint8_t rv_arr[8] = {0};
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("arr", rv_arr, sizeof(rv_arr), NULL));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(arr, rv_arr, 8);
}

/* ===================================================================
 *  测试入口
 * =================================================================== */

int main(void)
{
    UNITY_BEGIN();

    /* --- nkv_internal_init --- */
    RUN_TEST(test_NanoKV_InternalInit_ValidOps);
    RUN_TEST(test_NanoKV_InternalInit_NullOps);
    RUN_TEST(test_NanoKV_InternalInit_NullReadCallback);
    RUN_TEST(test_NanoKV_InternalInit_NullWriteCallback);
    RUN_TEST(test_NanoKV_InternalInit_NullEraseCallback);
    RUN_TEST(test_NanoKV_InternalInit_SectorCountTooSmall);
    RUN_TEST(test_NanoKV_InternalInit_SectorCountTooLarge);
    RUN_TEST(test_NanoKV_InternalInit_OddSectorCount);
    RUN_TEST(test_NanoKV_InternalInit_AlignZero);
    RUN_TEST(test_NanoKV_InternalInit_AlignNotPowerOfTwo);
    RUN_TEST(test_NanoKV_InternalInit_AlignTooLarge);

    /* --- nkv_scan --- */
    RUN_TEST(test_NanoKV_Scan_AfterFormat);
    RUN_TEST(test_NanoKV_Scan_BlankFlash);
    RUN_TEST(test_NanoKV_Scan_RecoverAfterReboot);

    /* --- nkv_format --- */
    RUN_TEST(test_NanoKV_Format_ClearsStorage);
    RUN_TEST(test_NanoKV_Format_FirstSectorValid);

    /* --- nkv_set --- */
    RUN_TEST(test_NanoKV_Set_Uint32Value);
    RUN_TEST(test_NanoKV_Set_StringValue);
    RUN_TEST(test_NanoKV_Set_SingleByte);
    RUN_TEST(test_NanoKV_Set_UpdateExistingKey);
    RUN_TEST(test_NanoKV_Set_MultipleKeys);
    RUN_TEST(test_NanoKV_Set_MaxValueLength);
    RUN_TEST(test_NanoKV_Set_MaxKeyLength);
    RUN_TEST(test_NanoKV_Set_KeyTooLong);
    RUN_TEST(test_NanoKV_Set_NullKey);
    RUN_TEST(test_NanoKV_Set_NullValueWithNonZeroLen);
    RUN_TEST(test_NanoKV_Set_Uint8LengthLimit);
    RUN_TEST(test_NanoKV_Set_StringLengthOverflow);
    RUN_TEST(test_NanoKV_Set_BeforeInit);

    /* --- nkv_get --- */
    RUN_TEST(test_NanoKV_Get_ExistingKey);
    RUN_TEST(test_NanoKV_Get_NullOutLen);
    RUN_TEST(test_NanoKV_Get_BufferSmallerThanValue);
    RUN_TEST(test_NanoKV_Get_KeyNotFound);
    RUN_TEST(test_NanoKV_Get_NullKey);
    RUN_TEST(test_NanoKV_Get_NullBuf);
    RUN_TEST(test_NanoKV_Get_BeforeInit);
    RUN_TEST(test_NanoKV_Get_AfterDelete);

    /* --- nkv_del --- */
    RUN_TEST(test_NanoKV_Del_ExistingKey);
    RUN_TEST(test_NanoKV_Del_NonExistingKey);
    RUN_TEST(test_NanoKV_Del_NullKey);

    /* --- nkv_exists --- */
    RUN_TEST(test_NanoKV_Exists_KeyPresent);
    RUN_TEST(test_NanoKV_Exists_KeyAbsent);
    RUN_TEST(test_NanoKV_Exists_NullKey);
    RUN_TEST(test_NanoKV_Exists_BeforeInit);

    /* --- nkv_get_usage --- */
    RUN_TEST(test_NanoKV_GetUsage_BasicCheck);
    RUN_TEST(test_NanoKV_GetUsage_IncreasesAfterWrite);
    RUN_TEST(test_NanoKV_GetUsage_NullParams);

    /* --- nkv_is_sector_valid --- */
    RUN_TEST(test_NanoKV_IsSectorValid_ActiveSector);
    RUN_TEST(test_NanoKV_IsSectorValid_BlankSector);

    /* --- 默认值 API --- */
    RUN_TEST(test_NanoKV_FindDefault_Exists);
    RUN_TEST(test_NanoKV_FindDefault_NotExists);
    RUN_TEST(test_NanoKV_FindDefault_NullKey);
    RUN_TEST(test_NanoKV_FindDefault_NoDefaults);
    RUN_TEST(test_NanoKV_GetDefault_FlashValuePriority);
    RUN_TEST(test_NanoKV_GetDefault_FallbackToDefault);
    RUN_TEST(test_NanoKV_GetDefault_NotFoundAnywhere);
    RUN_TEST(test_NanoKV_GetDefault_NullParams);
    RUN_TEST(test_NanoKV_ResetKey_RestoresDefault);
    RUN_TEST(test_NanoKV_ResetKey_KeyNotInDefaults);
    RUN_TEST(test_NanoKV_ResetKey_NullKey);
    RUN_TEST(test_NanoKV_ResetAll_RestoresAllDefaults);
    RUN_TEST(test_NanoKV_ResetAll_NoDefaults);

    /* --- 缓存 API --- */
#if NKV_CACHE_ENABLE
    RUN_TEST(test_NanoKV_Cache_HitAfterSet);
    RUN_TEST(test_NanoKV_Cache_ClearResetsStats);
    RUN_TEST(test_NanoKV_Cache_StatsNullParam);
    RUN_TEST(test_NanoKV_Cache_InvalidatedAfterDel);
#endif

    /* --- 增量 GC --- */
#if NKV_INCREMENTAL_GC
    RUN_TEST(test_NanoKV_GC_InitiallyInactive);
    RUN_TEST(test_NanoKV_GC_StepWhenNotNeeded);
    RUN_TEST(test_NanoKV_GC_DataIntegrityAfterGC);
#endif

    /* --- 状态机 / 掉电安全 --- */
    RUN_TEST(test_NanoKV_StateMachine_WriteUpdateDelete);

    /* --- 第2层：Record 编解码层 --- */
    RUN_TEST(test_Record_HeaderFields);
    RUN_TEST(test_Record_PayloadContent);
    RUN_TEST(test_Record_CrcRoundtrip);
    RUN_TEST(test_Record_Tombstone);
#if NKV_VERIFY_ON_READ
    RUN_TEST(test_Record_ReadValue_CorruptedCrc);
#endif

    /* --- 第3层：存储管理层 --- */
    RUN_TEST(test_Storage_SectorSwitchOnFull);
    RUN_TEST(test_Storage_GcPreservesData);
    RUN_TEST(test_Storage_AlignmentGuarantee);
    RUN_TEST(test_Storage_TwoPhaseCommitSafety);

    RUN_TEST(test_NanoKV_FlashWriteFail_ReturnsError);

    /* --- nkv_get_instance --- */
    RUN_TEST(test_NanoKV_GetInstance_NotNull);
    RUN_TEST(test_NanoKV_GetInstance_Initialized);

    /* --- 综合场景 --- */
    RUN_TEST(test_NanoKV_Integration_WriteRebootUpdateReboot);
    RUN_TEST(test_NanoKV_Integration_MixedDataTypes);

    return UNITY_END();
}
