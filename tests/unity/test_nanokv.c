/**
 * @file test_nanokv.c
 * @brief NanoKV 模块 Unity 单元测试
 * @details 覆盖 NanoKV 核心 API 的正常路径、边界值、空指针、错误码等测试类别。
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
    ops.sector_count = 17; /* > NKV_MAX_TRACKED_SECTORS(16) */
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
    /* setUp 已完成 init+scan，验证实例状态 */
    nkv_instance_t* inst = nkv_get_instance();
    TEST_ASSERT_EQUAL_UINT8(1, inst->initialized);
}

/* 正常路径：空白 Flash 自动格式化 */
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
    nkv_set("key1", &val, sizeof(val));

    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_format());
    TEST_ASSERT_EQUAL_UINT8(0, nkv_exists("key1"));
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

/* 字符串入口在长度转换为 uint8_t 前必须拒绝超限输入。 */
void test_NanoKV_Set_ValueLenExceedsMax(void)
{
    char value[NKV_MAX_VALUE_LEN + 2];
    memset(value, 'x', sizeof(value) - 1);
    value[sizeof(value) - 1] = '\0';
    uint32_t writes          = g_flash_write_count;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_set_str("too_long", value));
    TEST_ASSERT_EQUAL_UINT32(writes, g_flash_write_count);
}

/* 错误码：未初始化时调用 */
void test_NanoKV_Set_BeforeInit(void)
{
    /* 重新 init 但不 scan，initialized 为 0 */
    nkv_flash_ops_t ops;
    build_flash_ops(&ops);
    nkv_internal_init(&ops);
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
    nkv_set("magic", &val, sizeof(val));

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
    nkv_set("outlen", &val, sizeof(val));

    uint32_t read_val = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("outlen", &read_val, sizeof(read_val), NULL));
    TEST_ASSERT_EQUAL_UINT32(55, read_val);
}

/* 边界值：缓冲区小于实际值 → 截断读取 */
void test_NanoKV_Get_BufferSmallerThanValue(void)
{
    uint32_t val = 0x11223344;
    nkv_set("trunc", &val, sizeof(val));

    uint8_t small_buf[2] = {0};
    uint8_t len          = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get("trunc", small_buf, sizeof(small_buf), &len));
    TEST_ASSERT_EQUAL_UINT8(2, len);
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
    nkv_internal_init(&ops);

    uint32_t buf = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_INVALID, nkv_get("key", &buf, sizeof(buf), NULL));
}

/* 删除后读取返回 NOT_FOUND */
void test_NanoKV_Get_AfterDelete(void)
{
    uint32_t val = 77;
    nkv_set("gone", &val, sizeof(val));
    nkv_del("gone");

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
    nkv_set("delme", &val, sizeof(val));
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
    nkv_set("ex", &val, sizeof(val));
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
    nkv_internal_init(&ops);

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
    TEST_ASSERT_EQUAL_UINT32(TEST_SECTOR_SIZE * TEST_SECTOR_COUNT, total);
    TEST_ASSERT_GREATER_THAN_UINT32(0, used); /* 至少有扇区头 */
}

/* 写入后使用量增长 */
void test_NanoKV_GetUsage_IncreasesAfterWrite(void)
{
    uint32_t used_before = 0, used_after = 0, total = 0;
    nkv_get_usage(&used_before, &total);

    uint32_t val = 1;
    nkv_set("usage", &val, sizeof(val));
    nkv_get_usage(&used_after, NULL);

    TEST_ASSERT_GREATER_THAN_UINT32(used_before, used_after);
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

/* 格式化后第一个扇区有效 */
void test_NanoKV_IsSectorValid_ActiveSector(void)
{
    TEST_ASSERT_EQUAL_UINT8(1, nkv_is_sector_valid(0));
}

/* 未格式化的扇区无效 */
void test_NanoKV_IsSectorValid_BlankSector(void)
{
    /* 扇区 1-3 在初始化后未被使用 */
    TEST_ASSERT_EQUAL_UINT8(0, nkv_is_sector_valid(1));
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
    nkv_set("bright", &custom_val, sizeof(custom_val));

    uint32_t read_val = 0;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_get_default("bright", &read_val, sizeof(read_val), NULL));
    TEST_ASSERT_EQUAL_UINT32(99, read_val);
}

/* nkv_get_default：Flash 中无值时回退到默认值 */
void test_NanoKV_GetDefault_FallbackToDefault(void)
{
    nkv_set_defaults(s_test_defaults, TEST_DEFAULT_COUNT);

    /* "mode" 可能被 sync 写入了，先删除它 */
    nkv_del("mode");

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
    nkv_set("volume", &custom, sizeof(custom));

    /* 重置 */
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_reset_key("volume"));

    uint32_t read_val = 0;
    nkv_get("volume", &read_val, sizeof(read_val), NULL);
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
    nkv_set("bright", &v1, sizeof(v1));
    v2 = 222;
    nkv_set("volume", &v2, sizeof(v2));
    v3 = 9;
    nkv_set("mode", &v3, sizeof(v3));

    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_reset_all());

    uint32_t rv = 0;
    nkv_get("bright", &rv, sizeof(rv), NULL);
    TEST_ASSERT_EQUAL_UINT32(50, rv);
    nkv_get("volume", &rv, sizeof(rv), NULL);
    TEST_ASSERT_EQUAL_UINT32(70, rv);
    uint8_t rm = 0;
    nkv_get("mode", &rm, sizeof(rm), NULL);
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
    nkv_set("cached", &val, sizeof(val));

    /* 第一次 get：缓存未命中（set 内部已更新缓存，但 get 会命中） */
    uint32_t read_val = 0;
    nkv_get("cached", &read_val, sizeof(read_val), NULL);

    nkv_cache_stats_t stats;
    nkv_cache_stats(&stats);
    TEST_ASSERT_GREATER_THAN_UINT32(0, stats.hit_count);
}

/* cache_clear 清空缓存 */
void test_NanoKV_Cache_ClearResetsStats(void)
{
    uint32_t val = 1;
    nkv_set("cc", &val, sizeof(val));
    nkv_get("cc", &val, sizeof(val), NULL);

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
    nkv_set("deljc", &val, sizeof(val));
    nkv_del("deljc");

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
    TEST_ASSERT_EQUAL_UINT8(0, nkv_gc_step(1));
}

/* 大量写入触发 GC 后数据完整 */
void test_NanoKV_GC_DataIntegrityAfterGC(void)
{
    /* 写入足够多的键值填满扇区，触发自动 GC */
    uint32_t val;
    char     key[8];
    for (uint32_t i = 0; i < 200; i++)
    {
        val = i;
        /* 使用少量键反复更新，加速填满 */
        key[0] = 'g';
        key[1] = (char) ('0' + (i % 10));
        key[2] = '\0';
        nkv_set(key, &val, sizeof(val));
    }

    /* 验证最后写入的值 */
    for (uint32_t i = 0; i < 10; i++)
    {
        key[0]      = 'g';
        key[1]      = (char) ('0' + i);
        key[2]      = '\0';
        uint32_t rv = 0;
        if (nkv_get(key, &rv, sizeof(rv), NULL) == NKV_OK)
        {
            /* 最后一次写入该键的值应该是 190+i */
            uint32_t expected = 190 + i;
            TEST_ASSERT_EQUAL_UINT32(expected, rv);
        }
    }
}

#endif /* NKV_INCREMENTAL_GC */

/* ===================================================================
 *  掉电恢复 / 状态机测试
 * =================================================================== */

/* 状态流转：ERASED → WRITING → VALID → PRE_DEL → DELETED */
void test_NanoKV_StateMachine_WriteUpdateDelete(void)
{
    /* 写入（ERASED → WRITING → VALID） */
    uint32_t val = 123;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("sm", &val, sizeof(val)));
    TEST_ASSERT_EQUAL_UINT8(1, nkv_exists("sm"));

    /* 更新（旧 VALID → PRE_DEL → DELETED，新 WRITING → VALID） */
    val = 456;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("sm", &val, sizeof(val)));
    uint32_t rv = 0;
    nkv_get("sm", &rv, sizeof(rv), NULL);
    TEST_ASSERT_EQUAL_UINT32(456, rv);

    /* 删除 */
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_del("sm"));
    TEST_ASSERT_EQUAL_UINT8(0, nkv_exists("sm"));
}

/* ===================================================================
 *  第2层：Record 编解码层测试
 * =================================================================== */

/* record_encode：编码后头部字段正确 */
void test_Record_Encode_HeaderFields(void)
{
    uint8_t  buf[128];
    uint32_t size = nkv_record_encode(buf, "test", 4, "\x01\x02\x03", 3);

    nkv_entry_t* entry = (nkv_entry_t*) buf;
    TEST_ASSERT_EQUAL_HEX16(NKV_STATE_WRITING, entry->state);
    TEST_ASSERT_EQUAL_UINT8(4, entry->key_len);
    TEST_ASSERT_EQUAL_UINT8(3, entry->val_len);
    TEST_ASSERT_TRUE(size >= NKV_HEADER_SIZE + 4 + 3 + NKV_CRC_SIZE);
    /* 对齐到 4 字节 */
    TEST_ASSERT_EQUAL_UINT32(0, size % 4);
}

/* record_encode：键和值数据正确写入 payload */
void test_Record_Encode_PayloadContent(void)
{
    uint8_t buf[128];
    uint8_t val[3] = {0xAA, 0xBB, 0xCC};
    nkv_record_encode(buf, "abc", 3, val, 3);

    TEST_ASSERT_EQUAL_MEMORY("abc", buf + NKV_HEADER_SIZE, 3);
    TEST_ASSERT_EQUAL_MEMORY(val, buf + NKV_HEADER_SIZE + 3, 3);
}

/* record_encode：CRC 一致性（编码后立即可由 read_value 校验通过） */
void test_Record_Encode_CrcRoundtrip(void)
{
    uint8_t  buf[128];
    uint32_t val  = 0xDEADBEEF;
    uint32_t size = nkv_record_encode(buf, "crc", 3, &val, sizeof(val));

    /* 直接写入 mock flash 的活动扇区 */
    nkv_instance_t* inst    = nkv_get_instance();
    uint32_t        addr    = inst->write_offset;
    uint16_t*       state_p = (uint16_t*) buf;
    *state_p                = NKV_STATE_VALID; /* 模拟已提交 */

    memcpy(&g_flash[addr], buf, size);

    /* 用 record_read_value 读回并校验 CRC */
    nkv_entry_t entry;
    memcpy(&entry, buf, NKV_HEADER_SIZE);

    uint32_t  read_val = 0;
    uint8_t   len      = 0;
    nkv_err_t err      = nkv_record_read_value(addr, &entry, &read_val, sizeof(read_val), &len);
    TEST_ASSERT_EQUAL_INT32(NKV_OK, err);
    TEST_ASSERT_EQUAL_UINT8(sizeof(val), len);
    TEST_ASSERT_EQUAL_HEX32(0xDEADBEEF, read_val);
}

/* record_encode：val_len=0 时编码删除墓碑 */
void test_Record_Encode_Tombstone(void)
{
    uint8_t      buf[128];
    uint32_t     size  = nkv_record_encode(buf, "del", 3, NULL, 0);
    nkv_entry_t* entry = (nkv_entry_t*) buf;

    TEST_ASSERT_EQUAL_UINT8(0, entry->val_len);
    TEST_ASSERT_TRUE(size >= NKV_HEADER_SIZE + 3 + NKV_CRC_SIZE);
}

/* record_read_value：CRC 损坏时返回 NKV_ERR_CRC */
#if NKV_VERIFY_ON_READ
void test_Record_ReadValue_CorruptedCrc(void)
{
    uint8_t  buf[128];
    uint32_t val  = 42;
    uint32_t size = nkv_record_encode(buf, "bad", 3, &val, sizeof(val));

    uint16_t* state_p = (uint16_t*) buf;
    *state_p          = NKV_STATE_VALID;

    /* 故意篡改 CRC 字段 */
    uint32_t crc_offset = NKV_HEADER_SIZE + 3 + sizeof(val);
    buf[crc_offset] ^= 0xFF;

    nkv_instance_t* inst = nkv_get_instance();
    uint32_t        addr = inst->write_offset;
    memcpy(&g_flash[addr], buf, size);

    nkv_entry_t entry;
    memcpy(&entry, buf, NKV_HEADER_SIZE);

    uint32_t  read_val = 0;
    nkv_err_t err      = nkv_record_read_value(addr, &entry, &read_val, sizeof(read_val), NULL);
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_CRC, err);
}
#endif

/* ===================================================================
 *  第3层：存储管理层测试
 * =================================================================== */

/* storage 层：空间耗尽时触发扇区切换 */
void test_Storage_SectorSwitchOnFull(void)
{
    nkv_instance_t* inst           = nkv_get_instance();
    uint8_t         initial_sector = inst->active_sector;

    /* 持续写入直到扇区切换 */
    uint8_t val[32];
    char    key[8];
    memset(val, 0x55, sizeof(val));

    for (uint32_t i = 0; i < 200; i++)
    {
        key[0] = 's';
        key[1] = (char) ('0' + (i / 100));
        key[2] = (char) ('0' + ((i / 10) % 10));
        key[3] = (char) ('0' + (i % 10));
        key[4] = '\0';
        if (nkv_set(key, val, sizeof(val)) != NKV_OK)
            break;
    }

    /* 验证扇区已切换 */
    TEST_ASSERT_TRUE(inst->active_sector != initial_sector || inst->sector_seq > 1);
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
        key[0] = 'g';
        key[1] = (char) ('0' + (i % 5));
        key[2] = '\0';
        nkv_set(key, large, sizeof(large));
    }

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

    /* 写入不同长度值，验证 write_offset 始终对齐 */
    uint8_t sizes[] = {1, 2, 3, 5, 7, 13, 31};
    for (uint32_t i = 0; i < sizeof(sizes); i++)
    {
        uint8_t val[32];
        memset(val, (uint8_t) i, sizes[i]);
        char key[4] = {'a', (char) ('0' + i), '\0', '\0'};
        nkv_set(key, val, sizes[i]);
        TEST_ASSERT_EQUAL_UINT32(0, inst->write_offset % align);
    }
}

/* storage 层：两阶段提交的掉电安全 */
void test_Storage_TwoPhaseCommitSafety(void)
{
    /* 写入一个值 */
    uint32_t val = 999;
    TEST_ASSERT_EQUAL_INT32(NKV_OK, nkv_set("safe", &val, sizeof(val)));

    /* 模拟掉电：在第 1 次写入时失败（写入 WRITING 状态的记录时） */
    g_flash_write_fail_at = 1;
    uint32_t  val2        = 888;
    nkv_err_t err         = nkv_set("safe", &val2, sizeof(val2));
    flash_fault_reset();

    TEST_ASSERT_EQUAL_INT32(NKV_ERR_FLASH, err);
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
    g_flash_write_fail_at = 2; /* 第 2 次写入时失败 */

    uint32_t  val = 1;
    nkv_err_t err = nkv_set("fail", &val, sizeof(val));
    TEST_ASSERT_EQUAL_INT32(NKV_ERR_FLASH, err);
    flash_fault_reset();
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
    nkv_set("persist", &val, sizeof(val));

    /* 第一次"重启" */
    reinit_nkv();
    uint32_t rv = 0;
    nkv_get("persist", &rv, sizeof(rv), NULL);
    TEST_ASSERT_EQUAL_UINT32(100, rv);

    /* 更新 */
    val = 200;
    nkv_set("persist", &val, sizeof(val));

    /* 第二次"重启" */
    reinit_nkv();
    rv = 0;
    nkv_get("persist", &rv, sizeof(rv), NULL);
    TEST_ASSERT_EQUAL_UINT32(200, rv);
}

/* 反复读写不同类型数据 */
void test_NanoKV_Integration_MixedDataTypes(void)
{
    /* uint8_t */
    uint8_t u8 = 0xFF;
    nkv_set("u8", &u8, sizeof(u8));

    /* uint16_t */
    uint16_t u16 = 0x1234;
    nkv_set("u16", &u16, sizeof(u16));

    /* uint32_t */
    uint32_t u32 = 0xAABBCCDD;
    nkv_set("u32", &u32, sizeof(u32));

    /* 数组 */
    uint8_t arr[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    nkv_set("arr", arr, sizeof(arr));

    /* 逐一读取验证 */
    uint8_t rv8 = 0;
    nkv_get("u8", &rv8, sizeof(rv8), NULL);
    TEST_ASSERT_EQUAL_UINT8(0xFF, rv8);

    uint16_t rv16 = 0;
    nkv_get("u16", &rv16, sizeof(rv16), NULL);
    TEST_ASSERT_EQUAL_HEX16(0x1234, rv16);

    uint32_t rv32 = 0;
    nkv_get("u32", &rv32, sizeof(rv32), NULL);
    TEST_ASSERT_EQUAL_HEX32(0xAABBCCDD, rv32);

    uint8_t rv_arr[8] = {0};
    nkv_get("arr", rv_arr, sizeof(rv_arr), NULL);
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
    RUN_TEST(test_NanoKV_Set_ValueLenExceedsMax);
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
    RUN_TEST(test_Record_Encode_HeaderFields);
    RUN_TEST(test_Record_Encode_PayloadContent);
    RUN_TEST(test_Record_Encode_CrcRoundtrip);
    RUN_TEST(test_Record_Encode_Tombstone);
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
