/**
 * @file NanoKV_fee_test.c
 * @brief 验证双向布局、完整地址索引、换区与掉电恢复。
 */

#include "NanoKV.h"

#include <stdio.h>
#include <string.h>

static uint8_t         g_flash[2u * 128u * 1024u];
static nkv_flash_ops_t g_ops;
static uint32_t        g_reads, g_calls, g_erases, g_cut;
static uint32_t        g_test_pass, g_test_fail;

#define VALUE_SIZE 244u

#define TEST_ASSERT(cond)                                                                                              \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            printf("[FAIL] %s:%d %s\n", __func__, __LINE__, #cond);                                                    \
            g_test_fail++;                                                                                             \
            return;                                                                                                    \
        }                                                                                                              \
    }                                                                                                                  \
    while (0)

static uint8_t accessible(uint32_t addr, uint32_t len)
{
    uint32_t size = g_ops.sector_size * g_ops.sector_count;
    return (!g_cut || g_calls < g_cut) && addr <= size && len <= size - addr;
}

static int mock_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    g_reads++;
    if (!accessible(addr, len))
    {
        return -1;
    }
    memcpy(buf, g_flash + addr, len);
    return 0;
}

static int mock_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    g_calls++;
    if (!accessible(addr, len) || addr % g_ops.align || len % g_ops.align)
    {
        return -1;
    }
    /* 模拟每个编程单元只写一次的 NOR Flash。 */
    for (uint32_t i = 0; i < len; i++)
    {
        if (g_flash[addr + i] != 0xFF)
        {
            return -1;
        }
    }
    memcpy(g_flash + addr, buf, len);
    return 0;
}

static int mock_erase(uint32_t addr)
{
    g_calls++;
    g_erases++;
    if (!accessible(addr, g_ops.sector_size) || addr % g_ops.sector_size)
    {
        return -1;
    }
    memset(g_flash + addr, 0xFF, g_ops.sector_size);
    return 0;
}

static uint8_t reboot(void)
{
    g_cut = 0;
    return nkv_internal_init(&g_ops) == NKV_OK && nkv_scan() == NKV_OK;
}

static uint8_t setup(uint8_t sectors, uint32_t size)
{
    g_ops = (nkv_flash_ops_t) {mock_read, mock_write, mock_erase, 0, size, sectors, 4};
    memset(g_flash, 0xFF, size * sectors);
    return reboot();
}

/* 保留完整写入序号，超过 256 次后仍能识别误读的旧副本。 */
static void fill_blob(uint8_t* data, uint32_t value)
{
    memset(data, (uint8_t) value, VALUE_SIZE);
    memcpy(data, &value, sizeof(value));
}

static nkv_err_t set_blob(const char* key, uint32_t value)
{
    uint8_t data[VALUE_SIZE];
    fill_blob(data, value);
    return nkv_set(key, data, sizeof(data));
}

static uint8_t check_blob(const char* key, uint32_t value)
{
    uint8_t data[VALUE_SIZE], expected[VALUE_SIZE], len;
    fill_blob(expected, value);
    return nkv_get(key, data, sizeof(data), &len) == NKV_OK && len == sizeof(data) &&
           memcmp(data, expected, sizeof(data)) == 0;
}

/* 4 字节编程粒度下，低地址端是 8 字节元数据和两个独立的标志字。 */
static uint8_t check_record(uint32_t head, uint32_t data, const uint8_t* value, uint8_t len, uint32_t invalid)
{
    nkv_entry_t entry;
    uint32_t    valid, deleted;
    memcpy(&entry, g_flash + head, sizeof(entry));
    memcpy(&valid, g_flash + head + 8, sizeof(valid));
    memcpy(&deleted, g_flash + head + 12, sizeof(deleted));
    return entry.data_offset == data && entry.key_len == 3 && entry.val_len == len && valid == 0 &&
           deleted == invalid && memcmp(g_flash + data, "key", 3) == 0 &&
           (!len || memcmp(g_flash + data + 3, value, len) == 0);
}

static void test_layout(void)
{
    const uint8_t first[] = {1, 2, 3, 4}, next = 5;
    TEST_ASSERT(setup(2, 4096));
    const nkv_instance_t* kv   = nkv_get_instance();
    uint32_t              head = kv->write_offset;
    uint32_t              end  = kv->data_offset;
    TEST_ASSERT(sizeof(nkv_entry_t) == 8 && head == NKV_AREA_HDR_SIZE && end == 4096);
    TEST_ASSERT(nkv_record_size(3, 4) == 28 && nkv_record_size(3, 1) == 24 && nkv_record_size(3, 0) == 24);

    g_calls = 0;
    TEST_ASSERT(nkv_set("key", first, sizeof(first)) == NKV_OK && g_calls == 3);
    TEST_ASSERT(kv->write_offset == head + 16 && kv->data_offset == end - 12);
    TEST_ASSERT(check_record(head, end - 12, first, 4, UINT32_MAX));
    TEST_ASSERT(nkv_set("key", &next, 1) == NKV_OK && g_calls == 7);
    TEST_ASSERT(check_record(head, end - 12, first, 4, 0));
    TEST_ASSERT(check_record(head + 16, end - 20, &next, 1, UINT32_MAX));
    TEST_ASSERT(nkv_del("key") == NKV_OK && g_calls == 11);
    TEST_ASSERT(check_record(head + 16, end - 20, &next, 1, 0));
    TEST_ASSERT(check_record(head + 32, end - 28, NULL, 0, UINT32_MAX));
    TEST_ASSERT(reboot() && !nkv_exists("key"));
    TEST_ASSERT(kv->write_offset == head + 48 && kv->data_offset == end - 28);

    /* 写满时两端之间仍应保留一整个空白块头，换区后亦如此。 */
    uint8_t blank[16];
    memset(blank, 0xFF, sizeof(blank));
    g_erases = 0;
    for (uint8_t i = 0; i < 180 && !g_erases; i++)
    {
        TEST_ASSERT(nkv_set_u8("key", i) == NKV_OK);
        TEST_ASSERT(kv->write_offset + sizeof(blank) <= kv->data_offset);
        uint32_t addr = kv->active_sector * g_ops.sector_size + kv->write_offset;
        TEST_ASSERT(memcmp(g_flash + addr, blank, sizeof(blank)) == 0);
    }
    TEST_ASSERT(g_erases > 0);
    printf("[PASS] 双向布局、独立提交与失效标志、空白块头\n");
    g_test_pass++;
}

/* 填入冷键后只覆盖最后一个键，检查空间耗尽后还能持续写入。 */
static void test_updates(uint8_t sectors, uint32_t size, uint32_t keys, uint32_t writes)
{
    char key[16];
    TEST_ASSERT(setup(sectors, size));
    g_erases = 0;
    for (uint32_t i = 1; i <= writes; i++)
    {
        snprintf(key, sizeof(key), "k%03u", (unsigned) (i < keys ? i - 1 : keys - 1));
        nkv_err_t err = set_blob(key, i);
        if (err != NKV_OK)
        {
            printf("%u x %u B, 第 %u 次写入失败 (%d)\n", sectors, (unsigned) size, (unsigned) i, err);
        }
        TEST_ASSERT(err == NKV_OK);
    }
    /* 至少往返一次，逐个物理扇区核对擦除次数，避免只测到目标区的首扇区。 */
    const nkv_instance_t* kv    = nkv_get_instance();
    uint32_t              swaps = kv->gc_count;
    uint8_t               half  = sectors / 2u;
    TEST_ASSERT(swaps >= 2 && g_erases == swaps * half);
    for (uint8_t i = 0; i < sectors; i++)
    {
        uint32_t expected = swaps / 2u + (i >= half ? swaps % 2u : 0u);
        TEST_ASSERT(kv->erase_count[i] == expected);
    }
    TEST_ASSERT(reboot() && kv->active_sector == swaps % 2u * half && kv->sector_seq == swaps + 1u);
    for (uint32_t i = 0; i < keys; i++)
    {
        snprintf(key, sizeof(key), "k%03u", (unsigned) i);
        TEST_ASSERT(check_blob(key, i == keys - 1 ? writes : i + 1));
    }
    printf("[PASS] %u x %u B, %u 个键, %u 次写入, %u 次换区\n",
           sectors,
           (unsigned) size,
           (unsigned) keys,
           (unsigned) writes,
           (unsigned) swaps);
    g_test_pass++;
}

static void test_index_reads(void)
{
    uint32_t value;
    TEST_ASSERT(setup(2, 8192));
    TEST_ASSERT(nkv_set_u32("probe", 0) == NKV_OK);
    TEST_ASSERT(reboot());
    g_reads = 0;
    TEST_ASSERT(nkv_get_u32("probe", &value) == NKV_OK && value == 0);
    uint32_t initial = g_reads;

    /* 保留全部更新历史，重启清空可选 LFU，仅读取时计数。 */
    g_erases = 0;
    for (uint32_t i = 1; i <= 200; i++)
    {
        TEST_ASSERT(nkv_set_u32("probe", i) == NKV_OK);
    }
    TEST_ASSERT(reboot());
    TEST_ASSERT(g_erases == 0);
    g_reads = 0;
    TEST_ASSERT(nkv_get_u32("probe", &value) == NKV_OK && value == 200);
    printf("同键覆盖 200 次前后，首次读取分别调用 Flash %u、%u 次\n", (unsigned) initial, (unsigned) g_reads);
    TEST_ASSERT(initial > 0 && g_reads == initial);
    printf("[PASS] 历史版本增加后首次读取次数不变\n");
    g_test_pass++;
}

static void test_index(void)
{
    char     key[16];
    uint32_t value;
    TEST_ASSERT(setup(2, 16 * 1024));
    const nkv_instance_t* kv = nkv_get_instance();
    /* Aa 和 BB 的哈希相同，更新与删除必须核对完整键名。 */
    TEST_ASSERT(nkv_set_u32("Aa", 1) == NKV_OK);
    TEST_ASSERT(nkv_set_u32("BB", 2) == NKV_OK);
    for (uint32_t i = 2; i < NKV_INDEX_SIZE; i++)
    {
        snprintf(key, sizeof(key), "k%03u", (unsigned) i);
        TEST_ASSERT(nkv_set_u32(key, i) == NKV_OK);
    }
    TEST_ASSERT(kv->index_count == NKV_INDEX_SIZE);
    uint32_t calls = g_calls;
    TEST_ASSERT(nkv_set_u32("warm", 1) == NKV_ERR_INDEX_FULL && g_calls == calls);
    uint32_t         replacement = 3;
    nkv_batch_item_t batch[]     = {
        {"Aa",   &replacement, sizeof(replacement)},
        {"warm", &replacement, sizeof(replacement)}
    };
    TEST_ASSERT(nkv_set_multi(batch, 2) == NKV_ERR_INDEX_FULL && g_calls == calls);
    TEST_ASSERT(nkv_get_u32("Aa", &value) == NKV_OK && value == 1);
    TEST_ASSERT(nkv_set_u32("Aa", 3) == NKV_OK);
    TEST_ASSERT(reboot() && kv->index_count == NKV_INDEX_SIZE);
    TEST_ASSERT(nkv_get_u32("BB", &value) == NKV_OK && value == 2);
    TEST_ASSERT(nkv_get_u32("Aa", &value) == NKV_OK && value == 3);
    TEST_ASSERT(nkv_del("Aa") == NKV_OK);
    TEST_ASSERT(reboot() && kv->index_count == NKV_INDEX_SIZE - 1);
    g_erases = 0;
    for (uint32_t i = 0; i < 64; i++)
    {
        TEST_ASSERT(set_blob("warm", i) == NKV_OK);
    }
    TEST_ASSERT(g_erases > 0);
    TEST_ASSERT(reboot() && kv->index_count == NKV_INDEX_SIZE);
    TEST_ASSERT(check_blob("warm", 63));
    TEST_ASSERT(nkv_get_u32("Aa", &value) == NKV_ERR_NOT_FOUND);
    TEST_ASSERT(nkv_get_u32("BB", &value) == NKV_OK && value == 2);
    calls = g_calls;
    TEST_ASSERT(nkv_set_u32("Aa", 4) == NKV_ERR_INDEX_FULL && g_calls == calls);
    /* 用户表满时，内部版本键仍有专用位置。 */
    const nkv_default_t def = {"BB", &replacement, sizeof(replacement)};
    nkv_set_defaults(&def, 1);
    TEST_ASSERT(reboot() && kv->has_version && kv->index_count == NKV_INDEX_SIZE + 1);
    TEST_ASSERT(nkv_get_u32("BB", &value) == NKV_OK && value == 2);
    for (uint32_t i = 2; i < NKV_INDEX_SIZE; i++)
    {
        snprintf(key, sizeof(key), "k%03u", (unsigned) i);
        TEST_ASSERT(nkv_get_u32(key, &value) == NKV_OK && value == i);
    }
    printf("[PASS] 哈希冲突、满表拒写、更新及删除腾位后换区与重启\n");
    g_test_pass++;
}

/* 按实际介质地址注入。只有目标字节已写入后才拦截回读，不干扰查找和旧值比较。 */
typedef enum
{
    FAIL_BEFORE_PROGRAM,
    FAIL_AFTER_PROGRAM,
    CORRUPT_WRITE,
    FAIL_READBACK_ONCE,
    FAIL_READBACK
} fault_t;

static fault_t  g_fault;
static uint32_t g_target_addr;
static uint8_t  g_programmed, g_injected;

static int target_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    uint8_t match = addr <= g_target_addr && g_target_addr - addr < len;
    if (match && g_fault == FAIL_BEFORE_PROGRAM)
    {
        g_injected = 1;
        g_calls++;
        return -1;
    }
    int rc = mock_write(addr, buf, len);
    if (!rc && match)
    {
        g_programmed = 1;
        if (g_fault == CORRUPT_WRITE)
        {
            g_flash[g_target_addr] ^= 1u;
            g_injected = 1;
        }
        else if (g_fault == FAIL_AFTER_PROGRAM)
        {
            g_injected = 1;
            return -1;
        }
    }
    return rc;
}

static int target_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    uint8_t fail = g_fault == FAIL_READBACK || (g_fault == FAIL_READBACK_ONCE && !g_injected);
    if (g_programmed && fail && addr <= g_target_addr && g_target_addr - addr < len)
    {
        g_injected = 1;
        return -1;
    }
    return mock_read(addr, buf, len);
}

static void arm_fault(uint32_t addr, fault_t fault)
{
    g_programmed = g_injected       = 0;
    g_target_addr                   = addr;
    g_fault                         = fault;
    nkv_get_instance()->flash.write = target_write;
    nkv_get_instance()->flash.read  = target_read;
}

static uint8_t check_value(const uint8_t* expected, uint8_t len)
{
    uint8_t   data[VALUE_SIZE], size;
    nkv_err_t err = nkv_get("mode", data, sizeof(data), &size);
    if (!len)
    {
        return err == NKV_ERR_NOT_FOUND;
    }
    return err == NKV_OK && size == len && !memcmp(data, expected, size);
}

static void test_record_faults(uint8_t len)
{
    enum
    {
        HEADER,
        PAYLOAD,
        COMMIT,
        CLEAN
    };

    static const struct
    {
        uint8_t   stage;
        fault_t   fault;
        nkv_err_t result;
    } cases[] = {
        {COMMIT,  FAIL_BEFORE_PROGRAM, NKV_ERR_FLASH         },
        {COMMIT,  FAIL_AFTER_PROGRAM,  NKV_ERR_COMMITTED     },
        {CLEAN,   FAIL_BEFORE_PROGRAM, NKV_ERR_COMMITTED     },
        {CLEAN,   FAIL_AFTER_PROGRAM,  NKV_ERR_COMMITTED     },
#if NKV_VERIFY_ON_WRITE
        {HEADER,  CORRUPT_WRITE,       NKV_ERR_CRC           },
        {HEADER,  FAIL_READBACK,       NKV_ERR_FLASH         },
        {PAYLOAD, CORRUPT_WRITE,       NKV_ERR_CRC           },
        {PAYLOAD, FAIL_READBACK,       NKV_ERR_FLASH         },
        {COMMIT,  CORRUPT_WRITE,       NKV_ERR_CRC           },
        {COMMIT,  FAIL_READBACK_ONCE,  NKV_ERR_COMMITTED     },
        {COMMIT,  FAIL_READBACK,       NKV_ERR_COMMIT_UNKNOWN},
        {CLEAN,   CORRUPT_WRITE,       NKV_ERR_COMMITTED     },
        {CLEAN,   FAIL_READBACK,       NKV_ERR_COMMITTED     },
#endif
    };
    uint8_t old[VALUE_SIZE], next[VALUE_SIZE];
    fill_blob(old, 42);
    fill_blob(next, 43);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        TEST_ASSERT(setup(2, 4096));
        TEST_ASSERT(nkv_set("mode", old, sizeof(old)) == NKV_OK);
        const nkv_instance_t* kv    = nkv_get_instance();
        const uint32_t        head  = kv->write_offset;
        const uint32_t        start = kv->data_offset - (nkv_record_size(4, len) - 16);
        /* 值末字节跨过多个回读分片。删除记录改测 CRC 末字节，标志故障只破坏最后一个字节。 */
        const uint32_t targets[] = {head,
                                    start + 4 + (len ? len : NKV_CRC_SIZE) - 1,
                                    head + 11,
                                    NKV_AREA_HDR_SIZE + 15};
        arm_fault(targets[cases[i].stage], cases[i].fault);
        g_calls = 0;
        nkv_err_t err;
#if NKV_IMMEDIATE_ENABLE
        if (len == 1)
        {
            err = nkv_set_immediate("mode", next, len);
        }
        else
#endif
        {
            err = len ? nkv_set("mode", next, len) : nkv_del("mode");
        }
        TEST_ASSERT(g_injected && !nkv_is_busy() && g_calls == cases[i].stage + 1u);
        TEST_ASSERT(err == cases[i].result && nkv_get_job_result() == err);
        uint32_t flag;
        memcpy(&flag, g_flash + head + NKV_HEADER_SIZE, sizeof(flag));
        uint8_t committed = cases[i].result == NKV_ERR_COMMITTED || cases[i].result == NKV_ERR_COMMIT_UNKNOWN;
        TEST_ASSERT((flag == 0) == committed);
        const uint8_t* expected     = committed ? next : old;
        uint8_t        expected_len = committed ? len : sizeof(old);
        if (err == NKV_ERR_COMMIT_UNKNOWN)
        {
            TEST_ASSERT(!nkv_is_ready() && nkv_set_u32("mode", 0) == NKV_ERR_INVALID);
        }
        else
        {
            TEST_ASSERT(nkv_is_ready() && check_value(expected, expected_len));
        }
        TEST_ASSERT(reboot() && check_value(expected, expected_len));
        TEST_ASSERT(set_blob("mode", 44) == NKV_OK && reboot() && check_blob("mode", 44));
    }
    printf("[PASS] 记录值长 %u，%u 种故障的结果、提交标志、重启与重试\n",
           (unsigned) len,
           (unsigned) (sizeof(cases) / sizeof(cases[0])));
    g_test_pass++;
}

#if NKV_VERIFY_ON_GC
static void test_gc_verify(void)
{
    const uint32_t size   = 4096;
    const uint32_t commit = NKV_AREA_HDR_SIZE - 4;
    /* 两个键长都为 4，数据长度均为 244，换区后第一个值的末字节在区尾前 5 字节。 */
    const uint32_t offsets[] = {0, NKV_AREA_HDR_SIZE, NKV_AREA_HDR_SIZE + NKV_HEADER_SIZE, size - 5, commit};
    for (size_t j = 0; j < sizeof(offsets) / sizeof(offsets[0]); j++)
    {
        for (uint8_t fail_read = 0; fail_read <= 1; fail_read++)
        {
            TEST_ASSERT(setup(2, size));
            TEST_ASSERT(set_blob("cold", 42) == NKV_OK && set_blob("warm", 0) == NKV_OK);
            nkv_instance_t* kv = nkv_get_instance();
            TEST_ASSERT(kv->active_sector == 0);
            arm_fault(size + offsets[j], fail_read ? FAIL_READBACK : CORRUPT_WRITE);
            nkv_err_t err = NKV_OK;
            uint32_t  i   = 0;
            while (i < 40 && err == NKV_OK)
            {
                err = set_blob("warm", ++i);
            }
            TEST_ASSERT(g_injected);
            TEST_ASSERT(err == (fail_read ? NKV_ERR_FLASH : NKV_ERR_CRC));
            TEST_ASSERT(!nkv_is_busy() && !kv->gc_active);
            /* 仅区提交本身已写完、读取标志失败时，重启应选择物理上已提交的新区。 */
            uint8_t committed = fail_read && offsets[j] == commit;
            if (committed)
            {
                TEST_ASSERT(!nkv_is_ready());
            }
            TEST_ASSERT(reboot() && kv->active_sector == committed);
            TEST_ASSERT(check_blob("cold", 42) && check_blob("warm", i - 1));
            TEST_ASSERT(set_blob("warm", i) == NKV_OK);
            TEST_ASSERT(reboot() && kv->active_sector == 1 && check_blob("warm", i) && check_blob("cold", 42));
        }
    }
    printf("[PASS] 换区五处静默写错与回读失败，重启选区及重试\n");
    g_test_pass++;
}
#endif

static void test_source_crc(uint8_t corrupt_key)
{
    const uint8_t marker[] = {0xA7, 0x56, 0x9B, 0x1F, 0x32, 0xE5, 0x80, 0x69};
    uint8_t       data[sizeof(marker)];
    uint32_t      value;
    TEST_ASSERT(setup(2, 4096));
    if (NKV_INDEX_SIZE >= 3)
    {
        TEST_ASSERT(nkv_set_u32("safe", 42) == NKV_OK);
    }
    TEST_ASSERT(nkv_set("marker", marker, sizeof(marker)) == NKV_OK);

    /* 只有键名可识别时才允许隔离，键名损坏在任一策略下均应停止迁移。 */
    uint32_t pos = nkv_get_instance()->data_offset;
    TEST_ASSERT(memcmp(g_flash + pos, "marker", 6) == 0 && memcmp(g_flash + pos + 6, marker, sizeof(marker)) == 0);
    pos += corrupt_key ? 0u : 6u;
    g_flash[pos] ^= 1u;
    g_erases = 0;
    uint32_t  i;
    nkv_err_t err = NKV_OK;
    for (i = 1; i <= 40; i++)
    {
        err = set_blob("warm", i);
        if (err != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(g_erases && err == NKV_ERR_CRC);
    /* 只撤销源区故障。若错误提交了目标区，重启将看不到完整的旧数据。 */
    g_flash[pos] ^= 1u;
    TEST_ASSERT(reboot() && nkv_get_instance()->active_sector == 0);
    if (NKV_INDEX_SIZE >= 3)
    {
        TEST_ASSERT(nkv_get_u32("safe", &value) == NKV_OK && value == 42);
    }
    TEST_ASSERT(nkv_get("marker", data, sizeof(data), NULL) == NKV_OK && memcmp(data, marker, sizeof(data)) == 0);
    TEST_ASSERT(check_blob("warm", i - 1));
    TEST_ASSERT(set_blob("warm", i) == NKV_OK && check_blob("warm", i));
    printf("[PASS] 迁移源记录%s损坏未提交目标区\n", corrupt_key ? "键名" : "值");
    g_test_pass++;
}

#if NKV_ISOLATE_CORRUPT
static void test_isolate_bad_value(void)
{
    uint32_t         value;
    nkv_key_status_t status;
    nkv_stats_t      stats;
    TEST_ASSERT(setup(2, 4096));
    TEST_ASSERT(nkv_set_u32("BB", 42) == NKV_OK);
    TEST_ASSERT(nkv_set_u32("Aa", 123) == NKV_OK);
    const nkv_instance_t* kv = nkv_get_instance();
    uint8_t               damaged[2 + sizeof(value) + NKV_CRC_SIZE];
    g_flash[kv->data_offset + 2] ^= 1;
    memcpy(damaged, g_flash + kv->data_offset, sizeof(damaged));

    /* 第一次迁移由 GC 自己发现 CRC 错误，同哈希键 BB 必须一直有效。 */
    const char* hot = NKV_INDEX_SIZE == 2 ? "BB" : "warm";
    uint32_t    i   = 0;
    for (unsigned round = 0; round < 2; round++)
    {
        uint8_t src = kv->active_sector;
        while (kv->active_sector == src && i < 40)
        {
            TEST_ASSERT(set_blob(hot, ++i) == NKV_OK);
        }
        TEST_ASSERT(kv->active_sector != src && check_blob(hot, i));
        nkv_get_stats(&stats);
        TEST_ASSERT(stats.inconsistent_entries == 1 && stats.integrity_errors > 0);
        TEST_ASSERT(nkv_get_u32("Aa", &value) == NKV_ERR_CRC);
        TEST_ASSERT(nkv_get_u32("BB", &value) == NKV_OK && value == (NKV_INDEX_SIZE == 2 ? i : 42));
        TEST_ASSERT(reboot() && check_blob(hot, i));
        nkv_get_stats(&stats);
        TEST_ASSERT(stats.inconsistent_entries == 1);
        TEST_ASSERT(nkv_get_u32("Aa", &value) == NKV_ERR_CRC);
        TEST_ASSERT(nkv_get_key_status("Aa", &status) == NKV_OK && status == NKV_KEY_INCONSISTENT);
        TEST_ASSERT(nkv_get_key_status("BB", &status) == NKV_OK && status == NKV_KEY_VALID);
        TEST_ASSERT(nkv_get_u32("BB", &value) == NKV_OK && value == (NKV_INDEX_SIZE == 2 ? i : 42));
        uint8_t found = 0;
        for (uint16_t j = 0; j < kv->index_count; j++)
        {
            uint32_t pos = kv->active_sector * g_ops.sector_size + kv->index[j].data_offset;
            if (accessible(pos, sizeof(damaged)) && memcmp(g_flash + pos, damaged, sizeof(damaged)) == 0)
            {
                found++;
            }
        }
        TEST_ASSERT(found == 1);
    }
    TEST_ASSERT(nkv_del("Aa") == NKV_OK);
    nkv_get_stats(&stats);
    TEST_ASSERT(!stats.inconsistent_entries);
    TEST_ASSERT(reboot() && nkv_get_key_status("Aa", &status) == NKV_OK && status == NKV_KEY_MISSING);
    TEST_ASSERT(nkv_get_u32("Aa", &value) == NKV_ERR_NOT_FOUND);
    TEST_ASSERT(nkv_get_u32("BB", &value) == NKV_OK && value == (NKV_INDEX_SIZE == 2 ? i : 42));
    printf("[PASS] 损坏值及原 CRC 跨两次换区保留，同哈希键不受影响，删除可恢复\n");
    g_test_pass++;
}
#endif

static void test_overwrite_bad_value(void)
{
    uint32_t         value;
    nkv_key_status_t status;
    nkv_stats_t      stats;
    TEST_ASSERT(setup(2, 4096));
    TEST_ASSERT(nkv_set_u32("mode", 42) == NKV_OK);
    TEST_ASSERT(nkv_get_u32("mode", &value) == NKV_OK && value == 42);
    g_flash[nkv_get_instance()->data_offset + strlen("mode")] ^= 1;
    /* 即使 LFU 中有副本，状态查询也必须读取介质。 */
    TEST_ASSERT(nkv_get_key_status("mode", &status) == NKV_OK && status == NKV_KEY_INCONSISTENT);
    TEST_ASSERT(nkv_get_u32("mode", &value) == NKV_ERR_CRC);
    TEST_ASSERT(reboot());
    /* 挂载已标记不一致，即使关闭每次读取校验也不能返回坏值。 */
    TEST_ASSERT(nkv_get_u32("mode", &value) == NKV_ERR_CRC);
    TEST_ASSERT(nkv_set_u32("mode", 43) == NKV_OK);
    TEST_ASSERT(nkv_get_key_status("mode", &status) == NKV_OK && status == NKV_KEY_VALID);
    nkv_get_stats(&stats);
    TEST_ASSERT(!stats.inconsistent_entries);
    TEST_ASSERT(reboot() && nkv_get_u32("mode", &value) == NKV_OK && value == 43);
    printf("[PASS] 可用同长度新值覆盖 CRC 损坏的旧值\n");
    g_test_pass++;
}

static void test_batch_capacity(void)
{
    uint8_t          data[VALUE_SIZE] = {1};
    char             keys[16][8];
    nkv_batch_item_t batch[16];
    TEST_ASSERT(setup(2, 4096));
    for (unsigned i = 0; i < 16; i++)
    {
        snprintf(keys[i], sizeof(keys[i]), "b%03u", i);
        batch[i] = (nkv_batch_item_t) {keys[i], data, sizeof(data)};
    }
    uint32_t    calls = g_calls;
    nkv_stats_t stats;
    nkv_get_stats(&stats);
    nkv_err_t expected =
        NKV_INDEX_SIZE * nkv_record_size(4, VALUE_SIZE) <= stats.live_limit ? NKV_ERR_INDEX_FULL : NKV_ERR_NO_SPACE;
    TEST_ASSERT(nkv_set_multi(batch, 16) == expected && g_calls == calls);
    for (unsigned i = 0; i < 16; i++)
    {
        batch[i].key = keys[0];
        batch[i].len -= i;
    }
    TEST_ASSERT(nkv_set_multi(batch, 16) == NKV_OK && reboot());
    uint8_t len;
    TEST_ASSERT(nkv_get(keys[0], data, sizeof(data), &len) == NKV_OK && len == sizeof(data) - 15);
    printf("[PASS] 批量容量预检和重复键\n");
    g_test_pass++;
}

#if NKV_NS_ENABLE
static void test_namespace_capacity(void)
{
    TEST_ASSERT(setup(2, 32 * 1024));
    TEST_ASSERT(nkv_set_u32("keep", 42) == NKV_OK);
    char key[8];
    for (unsigned i = 1; i < NKV_INDEX_SIZE; i++)
    {
        snprintf(key, sizeof(key), "x%u", i);
        TEST_ASSERT(nkv_set_ns("test", key, &i, sizeof(i)) == NKV_OK);
    }
    TEST_ASSERT(nkv_get_instance()->index_count == NKV_INDEX_SIZE);
    TEST_ASSERT(nkv_del_ns_all("test") == NKV_OK);
    TEST_ASSERT(nkv_get_instance()->index_count == 1);
    TEST_ASSERT(nkv_del_ns_all("test") == NKV_ERR_NOT_FOUND);
    g_erases = 0;
    for (uint32_t i = 0; !g_erases && i < 128; i++)
    {
        TEST_ASSERT(set_blob("keep", i) == NKV_OK);
    }
    TEST_ASSERT(g_erases && nkv_get_instance()->index_count == 1);
    TEST_ASSERT(reboot() && nkv_get_instance()->index_count == 1 && nkv_exists("keep"));
    TEST_ASSERT(nkv_del_ns_all("test") == NKV_ERR_NOT_FOUND);
    printf("[PASS] 满表分批删除命名空间，换区和重启后索引占用正确\n");
    g_test_pass++;
}
#endif

static void test_swap_faults(uint8_t sectors, uint32_t size)
{
    uint32_t limit = 0, swap_write = 0, value;
    /* 每条覆盖记录至少包含 VALUE_SIZE 字节，单区容量给出首次换区的写入次数上界。 */
    const uint32_t max_writes   = size * (sectors / 2u) / VALUE_SIZE + 1u;
    const uint32_t update_calls = 4u; /* 块头、数据、提交、旧块失效 */
    /* 先记录首次擦除所在写入结束前的操作数，再逐次重放并在每个编程/擦除操作之前断电。 */
    for (uint32_t cut = 0; cut <= limit; cut++)
    {
        TEST_ASSERT(setup(sectors, size));
        TEST_ASSERT(nkv_set_u32("cold", 42) == NKV_OK);
        TEST_ASSERT(nkv_set_u32("gone", 7) == NKV_OK);
        TEST_ASSERT(nkv_del("gone") == NKV_OK);
        TEST_ASSERT(set_blob("warm", 0) == NKV_OK);
        g_calls = g_erases = 0;
        g_cut              = cut;
        for (uint32_t i = 1; i <= max_writes; i++)
        {
            nkv_err_t err = set_blob("warm", i);
            if (!cut && !g_erases)
            {
                TEST_ASSERT(g_calls == i * update_calls);
            }
            else if (cut && g_calls >= cut)
            {
                uint32_t invalidate = i == swap_write ? limit : i * update_calls;
                TEST_ASSERT(i <= swap_write && invalidate >= cut);
                /* 覆盖写最后一步才让旧块失效。此步前断电应读新值，更早断电应读旧值。 */
                uint8_t committed = cut == invalidate;
                /* 若恰在提交编程前断电，此后回读同样失败，运行时无法确认实际结果。 */
                uint8_t   unknown  = cut + 1 == invalidate;
                nkv_err_t expected = committed ? NKV_ERR_COMMITTED : (unknown ? NKV_ERR_COMMIT_UNKNOWN : NKV_ERR_FLASH);
                TEST_ASSERT(g_calls == cut && err == expected);
                TEST_ASSERT(!unknown || !nkv_is_ready());
                TEST_ASSERT(reboot());
                /* 最后四次编程属于换区后的原请求，进入它们之前新区必须已提交。 */
                uint8_t active = cut > limit - update_calls ? sectors / 2u : 0;
                TEST_ASSERT(nkv_get_instance()->active_sector == active);
                TEST_ASSERT(nkv_get_u32("cold", &value) == NKV_OK && value == 42);
                TEST_ASSERT(nkv_get_u32("gone", &value) == NKV_ERR_NOT_FOUND);
                TEST_ASSERT(check_blob("warm", committed ? i : i - 1));
                TEST_ASSERT(set_blob("warm", i + 1) == NKV_OK && reboot() && check_blob("warm", i + 1));
                break;
            }
            TEST_ASSERT(err == NKV_OK);
            if (g_erases)
            {
                TEST_ASSERT(!cut && g_erases == sectors / 2u && nkv_get_instance()->gc_count == 1);
                swap_write = i;
                limit      = g_calls;
                break;
            }
        }
        TEST_ASSERT(!g_cut && limit > update_calls);
    }
    printf("[PASS] %u x %u B，写入至首次换区共 %u 个编程和擦除故障点\n", sectors, (unsigned) size, (unsigned) limit);
    g_test_pass++;
}

int main(void)
{
    test_layout();
    const uint32_t keys = NKV_INDEX_SIZE < 12 ? NKV_INDEX_SIZE : 12;

    /* 保留 4 KiB 场景。增加物理扇区数时将单区控制在 4~8 KiB，限制重放耗时。 */
    static const struct
    {
        uint8_t  sectors;
        uint32_t size;
    } layouts[] = {
        {2,  4096},
        {4,  4096},
        {6,  2048},
        {8,  1024},
        {10, 1024},
        {12, 1024},
        {14, 1024},
        {16, 1024}
    };

    for (size_t i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++)
    {
        test_updates(layouts[i].sectors, layouts[i].size, keys, 110);
        test_swap_faults(layouts[i].sectors, layouts[i].size);
    }
    test_updates(2, 128 * 1024, NKV_INDEX_SIZE, 2000);
    test_index_reads();
    test_index();
    test_record_faults(VALUE_SIZE);
    test_record_faults(0);
#if NKV_IMMEDIATE_ENABLE
    test_record_faults(1);
#endif
#if NKV_VERIFY_ON_GC
    test_gc_verify();
#endif
    test_source_crc(1);
#if !NKV_ISOLATE_CORRUPT
    test_source_crc(0);
#else
    test_isolate_bad_value();
#endif
    test_overwrite_bad_value();
    test_batch_capacity();
#if NKV_NS_ENABLE
    test_namespace_capacity();
#endif
    printf("通过 %u 项，失败 %u 项\n", (unsigned) g_test_pass, (unsigned) g_test_fail);
    return g_test_fail ? -1 : 0;
}
