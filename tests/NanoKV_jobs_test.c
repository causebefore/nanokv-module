/**
 * @file NanoKV_jobs_test.c
 * @brief 回归主动 GC、异步任务、完成通知与紧急写入配额。
 * @details 按开关测试主动 GC 和异步任务。启用异步及紧急写入时再测试配额。
 */

#include "NanoKV.h"
#include "NanoKV_port.h"

#include <stdio.h>
#include <string.h>

#if NKV_ASYNC_ENABLE || NKV_INCREMENTAL_GC

    /* 大索引配置也要先触及槽位上限，避免过早耗尽存活数据预算。 */
    #define SECTOR_SIZE ((NKV_INDEX_SIZE * 32u + 1024u + 4095u) / 4096u * 4096u)

static uint8_t  g_flash[2 * SECTOR_SIZE];
static uint32_t g_reads;
static uint32_t g_writes;
static uint32_t g_erases;
static uint8_t  g_fail_write;
static uint8_t  g_fail_erase;
static uint8_t  g_fail_read;
static uint8_t  g_lose_commit;
static uint32_t g_test_pass;
static uint32_t g_test_fail;

    #define TEST_ASSERT(cond, msg)                                                                                     \
        do                                                                                                             \
        {                                                                                                              \
            if (!(cond))                                                                                               \
            {                                                                                                          \
                printf("[FAIL] %s (line %d)\n", msg, __LINE__);                                                        \
                g_test_fail++;                                                                                         \
                return;                                                                                                \
            }                                                                                                          \
            g_test_pass++;                                                                                             \
        }                                                                                                              \
        while (0)

static int mock_flash_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    g_reads++;
    if (g_fail_read || addr >= sizeof(g_flash) || len > sizeof(g_flash) - addr)
    {
        g_fail_read = 0;
        return -1;
    }
    memcpy(buf, g_flash + addr, len);
    return 0;
}

static int mock_flash_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    g_writes++;
    if (addr >= sizeof(g_flash) || len > sizeof(g_flash) - addr || addr % 4 || len % 4)
    {
        return -1;
    }
    if (g_fail_write && --g_fail_write == 0)
    {
        g_fail_read   = g_lose_commit;
        g_lose_commit = 0;
        return -1;
    }
    for (uint32_t i = 0; i < len; i++)
    {
        g_flash[addr + i] &= buf[i];
    }
    return 0;
}

static int mock_flash_erase(uint32_t addr)
{
    g_erases++;
    if (g_fail_erase || addr >= sizeof(g_flash) || addr % SECTOR_SIZE)
    {
        g_fail_erase = 0;
        return -1;
    }
    memset(g_flash + addr, 0xff, SECTOR_SIZE);
    return 0;
}

static const nkv_flash_ops_t g_ops = {mock_flash_read, mock_flash_write, mock_flash_erase, 0, SECTOR_SIZE, 2, 4};

static nkv_err_t reboot(void)
{
    nkv_err_t err = nkv_internal_init(&g_ops);
    return err == NKV_OK ? nkv_scan() : err;
}

    #if NKV_JOB_CALLBACK_ENABLE
static uint32_t       g_notices;
static nkv_job_type_t g_notified_job;
static nkv_err_t      g_notified_result;
static uint8_t        g_result_ready;

static void on_job(nkv_job_type_t job, nkv_err_t result)
{
    g_notices++;
    g_notified_job    = job;
    g_notified_result = result;
    g_result_ready    = !nkv_is_busy() && nkv_get_job_result() == result;
}

static uint8_t notified_once(nkv_job_type_t job, nkv_err_t result)
{
    uint8_t ok = g_notices == 1 && g_result_ready && g_notified_job == job && g_notified_result == result;
    nkv_task(); /* 再次轮询空闲任务不应重复派发。 */
    ok        = ok && g_notices == 1;
    g_notices = 0;
    return ok;
}

        #define EXPECT_NOTICE(job, result)                                                                             \
            TEST_ASSERT(notified_once(job, result), #job " 仅通知一次且结果已发布 " #result)
        #define EXPECT_SILENT() TEST_ASSERT(!g_notices, "同步操作、被拒请求和中间状态不应通知")
    #else
        #define EXPECT_NOTICE(job, result) ((void) 0)
        #define EXPECT_SILENT()            ((void) 0)
    #endif

static nkv_err_t finish_job(void)
{
    /* 卡住时以 BUSY 结束测试，避免误把已受理的请求当成已完成。 */
    for (uint32_t i = 0; i < SECTOR_SIZE && nkv_is_busy(); i++)
    {
        uint32_t before = g_writes + g_erases;
        nkv_task();
        if (g_writes + g_erases - before > 1)
        {
            printf("[FAIL] 一次 nkv_task 执行了多次编程或擦除\n");
            return NKV_ERR_INVALID;
        }
    }
    return nkv_is_busy() ? NKV_ERR_BUSY : nkv_get_job_result();
}

    #if NKV_INCREMENTAL_GC
static void test_gc_request(void)
{
    printf("\n=== 主动 GC 请求、失败重试和结果通知 ===\n");
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(nkv_internal_init(&g_ops) == NKV_OK && nkv_gc_request() == NKV_ERR_INVALID, "未挂载不能换区");
    TEST_ASSERT(nkv_scan() == NKV_OK && nkv_set_u32("mode", 1) == NKV_OK, "写入首条记录");
    uint32_t io = g_reads + g_writes + g_erases;
    TEST_ASSERT(nkv_gc_request() == NKV_GC_NOT_NEEDED && !nkv_is_busy() && g_reads + g_writes + g_erases == io,
                "无垃圾时不排队也不操作 Flash");
    TEST_ASSERT(nkv_set_u32("mode", 2) == NKV_OK, "产生可回收空间");
    nkv_stats_t before, after;
    nkv_get_stats(&before);
    io = g_reads + g_writes + g_erases;
    TEST_ASSERT(nkv_gc_request() == NKV_OK && nkv_gc_active() && nkv_get_job_result() == NKV_ERR_BUSY &&
                    nkv_gc_request() == NKV_ERR_BUSY && g_reads + g_writes + g_erases == io,
                "受理时不执行 I/O，拒绝重复请求");
    EXPECT_SILENT();
    g_fail_erase = 1;
    TEST_ASSERT(finish_job() == NKV_ERR_FLASH && !g_fail_erase && !nkv_gc_active(), "目标区擦除失败，释放任务槽");
    EXPECT_NOTICE(NKV_JOB_GC, NKV_ERR_FLASH);
    TEST_ASSERT(nkv_gc_request() == NKV_OK && !nkv_gc_step(UINT8_MAX) && nkv_get_job_result() == NKV_OK,
                "重试请求也可由分步接口推进");
    EXPECT_NOTICE(NKV_JOB_GC, NKV_OK);
    nkv_get_stats(&after);
    TEST_ASSERT(before.garbage_bytes && !after.garbage_bytes && after.active_sector != before.active_sector &&
                    after.gc_count == before.gc_count + 1 && after.sector_seq == before.sector_seq + 1,
                "实际换区一次且垃圾已回收");
    uint32_t value;
    TEST_ASSERT(reboot() == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK && value == 2 &&
                    nkv_gc_request() == NKV_GC_NOT_NEEDED,
                "重启后保留最新值且无需再次回收");
    TEST_ASSERT(nkv_set_u32("mode", 3) == NKV_OK && nkv_gc_step(1) && finish_job() == NKV_OK,
                "原有手动分步回收仍可独立执行");
    nkv_get_stats(&after);
    TEST_ASSERT(after.gc_count == 1 && !after.garbage_bytes, "确认手动回收完成");
    EXPECT_SILENT();
}
    #endif

    #if NKV_ASYNC_ENABLE
static void test_async(void)
{
    printf("\n=== 异步任务与失败恢复 ===\n");
    memset(g_flash, 0xff, sizeof(g_flash));
    uint32_t io = g_reads + g_writes + g_erases;
    TEST_ASSERT(nkv_internal_init(&g_ops) == NKV_OK && nkv_scan_async() == NKV_OK && nkv_is_busy() &&
                    g_reads + g_writes + g_erases == io,
                "受理异步初始化时不操作 Flash");
    g_fail_read = 1;
    TEST_ASSERT(finish_job() == NKV_ERR_FLASH && !g_fail_read && !nkv_is_ready(), "异步挂载上报读取错误");
    EXPECT_NOTICE(NKV_JOB_INIT, NKV_ERR_FLASH);
    TEST_ASSERT(nkv_scan_async() == NKV_OK && finish_job() == NKV_OK && nkv_is_ready(), "异步挂载重试成功");
    EXPECT_NOTICE(NKV_JOB_INIT, NKV_OK);
    TEST_ASSERT(nkv_scan_async() == NKV_OK && !nkv_is_busy(), "已挂载时重复扫描不创建任务");
    char     key[]  = "mode";
    uint32_t value  = 42;
    uint32_t writes = g_writes;
    TEST_ASSERT(nkv_set_async(NULL, &value, sizeof(value)) == NKV_ERR_INVALID, "拒绝非法请求");
    TEST_ASSERT(nkv_set_async(key, &value, sizeof(value)) == NKV_OK, "受理请求");
    key[0] = 'x';
    value  = 99;
    TEST_ASSERT(nkv_is_busy() && nkv_get_job_result() == NKV_ERR_BUSY && g_writes == writes, "尚未提交");
    TEST_ASSERT(nkv_set_async(key, &value, sizeof(value)) == NKV_ERR_BUSY && nkv_del_async("mode") == NKV_ERR_BUSY,
                "拒绝后续异步请求，保留原任务类型");
        #if NKV_INCREMENTAL_GC
    TEST_ASSERT(nkv_gc_request() == NKV_ERR_BUSY, "主动回收不能抢占写任务");
        #endif
    TEST_ASSERT(nkv_del("mode") == NKV_ERR_BUSY, "同步删除不能抢占任务");
        #if NKV_IMMEDIATE_ENABLE
    TEST_ASSERT(!nkv_immediate_ready(), "有任务时紧急写未就绪");
    TEST_ASSERT(nkv_set_immediate_keys(NULL, 0) == NKV_ERR_BUSY, "执行中不能改紧急键名单");
    TEST_ASSERT(nkv_set_immediate(key, &value, sizeof(value)) == NKV_ERR_BUSY, "紧急写不能抢占任务");
        #endif
    EXPECT_SILENT();
    TEST_ASSERT(finish_job() == NKV_OK, "写入完成");
    EXPECT_NOTICE(NKV_JOB_SET, NKV_OK);
    TEST_ASSERT(reboot() == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK && value == 42, "复制键和值");
        #if NKV_SKIP_UNCHANGED
    writes = g_writes;
    TEST_ASSERT(nkv_set_async("mode", &value, sizeof(value)) == NKV_OK && nkv_is_busy() && finish_job() == NKV_OK &&
                    g_writes == writes,
                "异步同值更新完成比较后跳过编程");
    EXPECT_NOTICE(NKV_JOB_SET, NKV_OK);
        #endif

    value = 77;
    TEST_ASSERT(nkv_set_async("mode", &value, sizeof(value)) == NKV_OK, "受理更新");
    g_fail_write = 1;
    TEST_ASSERT(finish_job() == NKV_ERR_FLASH && !g_fail_write, "上报实际写入失败");
    EXPECT_NOTICE(NKV_JOB_SET, NKV_ERR_FLASH);
    TEST_ASSERT(reboot() == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK && value == 42, "失败保留旧值");

    value        = 88;
    g_fail_write = 4; /* 只有旧块失效失败。 */
    TEST_ASSERT(nkv_set_async("mode", &value, sizeof(value)) == NKV_OK && finish_job() == NKV_ERR_COMMITTED &&
                    !g_fail_write && nkv_is_ready(),
                "新值已提交，清理失败单独上报");
    EXPECT_NOTICE(NKV_JOB_SET, NKV_ERR_COMMITTED);
    TEST_ASSERT(reboot() == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK && value == 88, "清理失败后新值已生效");

    g_fail_write  = 3; /* 删除记录的提交标志编程失败，其结果也无法回读。 */
    g_lose_commit = 1;
    TEST_ASSERT(nkv_del_async("mode") == NKV_OK && finish_job() == NKV_ERR_COMMIT_UNKNOWN && !nkv_is_ready() &&
                    !g_fail_write && !g_fail_read && !g_lose_commit,
                "提交状态未知时等待重新挂载");
    EXPECT_NOTICE(NKV_JOB_DEL, NKV_ERR_COMMIT_UNKNOWN);
    TEST_ASSERT(reboot() == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK && value == 88, "未落盘的删除不生效");
    TEST_ASSERT(nkv_del_async("mode") == NKV_OK && finish_job() == NKV_OK, "异步删除");
    EXPECT_NOTICE(NKV_JOB_DEL, NKV_OK);
    TEST_ASSERT(reboot() == NKV_OK && nkv_get_u32("mode", &value) == NKV_ERR_NOT_FOUND, "重启后删除生效");
        #if NKV_JOB_CALLBACK_ENABLE
    nkv_set_job_callback(NULL);
    TEST_ASSERT(nkv_set_async("mode", &value, sizeof(value)) == NKV_OK && finish_job() == NKV_OK,
                "解除通知后仍可轮询完成结果");
    EXPECT_SILENT();
    nkv_set_job_callback(on_job);
        #endif
}
    #endif

    #if NKV_ASYNC_ENABLE && NKV_IMMEDIATE_ENABLE
static void test_immediate(void)
{
    printf("\n=== 紧急写入配额与异步换区 ===\n");
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(reboot() == NKV_OK && reboot() == NKV_OK, "重启后再测量可写空间");
    uint8_t     payload[NKV_IMMEDIATE_MAX_VALUE] = {0x5a};
    const char* key                              = "emergency_state";
        #if NKV_IMMEDIATE_MAX_VALUE < UINT8_MAX
    uint8_t too_long[NKV_IMMEDIATE_MAX_VALUE + 1] = {0};
    TEST_ASSERT(nkv_set_immediate(key, too_long, sizeof(too_long)) == NKV_ERR_INVALID, "拒绝超长紧急数据");
        #endif

    /* 重复更新同一键，无需依赖区域头大小或内部版本键的写入时机。 */
    uint32_t       used, total;
    uint32_t       value      = 0;
    const uint32_t gap        = 16; /* 4 字节对齐的空白块头 */
    uint32_t       size       = nkv_record_size(4, sizeof(value));
    uint32_t       max_record = nkv_record_size(NKV_MAX_KEY_LEN - 1, sizeof(payload));
    uint32_t       reserve    = NKV_IMMEDIATE_RESERVE > max_record ? NKV_IMMEDIATE_RESERVE : max_record;
    nkv_get_usage(&used, &total);
    TEST_ASSERT(size > 0 && max_record > 0 && total == SECTOR_SIZE && used + size + gap + reserve <= total,
                "可获取活动区写入位置");
    uint32_t count = (total - reserve - gap - used) / size;
    for (uint32_t i = 1; i <= count; i++)
    {
        if (nkv_set_u32("bulk", i) != NKV_OK)
        {
            break;
        }
        value = i;
    }
    nkv_get_usage(&used, &total);
    TEST_ASSERT(value == count && used + gap + reserve <= total && used + gap + reserve + size > total,
                "常规追加已到达预留空间的边界");
    TEST_ASSERT(nkv_immediate_ready(), "预留空间可供紧急写入");
    uint32_t erases    = g_erases;
    uint32_t remaining = (total - gap - used) / max_record;
    for (uint32_t i = 0; i < remaining; i++)
    {
        payload[0]++;
        TEST_ASSERT(nkv_immediate_ready() && nkv_set_immediate(key, payload, sizeof(payload)) == NKV_OK,
                    "边界处可写紧急数据");
    }
    TEST_ASSERT(!nkv_immediate_ready(), "配额已不足以追加下一条最大紧急记录");
    uint8_t last = payload[0];
    payload[0]++;
    uint32_t writes = g_writes;
    TEST_ASSERT(nkv_set_immediate(key, payload, sizeof(payload)) == NKV_ERR_NO_SPACE, "拒绝超额追加");
    TEST_ASSERT(g_erases == erases && g_writes == writes, "紧急写不擦除，超额请求不写入");
    TEST_ASSERT(reboot() == NKV_OK && nkv_set_immediate_keys(&key, 1) == NKV_OK && !nkv_immediate_ready(),
                "即使满表时已有紧急键，重启也不凭空恢复配额");

    nkv_stats_t before, after;
    nkv_get_stats(&before);
    value++;
    TEST_ASSERT(nkv_set_async("bulk", &value, sizeof(value)) == NKV_OK, "受理触发换区的更新");
    EXPECT_SILENT();
    value = 0;
    TEST_ASSERT(finish_job() == NKV_OK, "换区并提交原请求");
    EXPECT_NOTICE(NKV_JOB_SET, NKV_OK);
    nkv_get_stats(&after);
    TEST_ASSERT(after.gc_count > before.gc_count && nkv_immediate_ready(), "实际换区后恢复紧急配额");
    TEST_ASSERT(reboot() == NKV_OK && nkv_get_u32("bulk", &value) == NKV_OK && value == count + 1,
                "换区未覆盖待写数据");
    uint8_t len;
    TEST_ASSERT(nkv_get(key, payload, sizeof(payload), &len) == NKV_OK && len == sizeof(payload) && payload[0] == last,
                "换区后紧急记录仍可读");
}

        #if NKV_INDEX_SIZE >= 32
static void test_live_reserve(void)
{
    /* 即使普通键已用尽存活数据预算，也应该能新增一个紧急键。 */
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(reboot() == NKV_OK, "预留容量测试初始化");
    uint8_t   payload[NKV_MAX_VALUE_LEN] = {0};
    char      key[16];
    nkv_err_t err = NKV_OK;
    for (unsigned i = 0; i < SECTOR_SIZE / 256u + 1u && err == NKV_OK; i++)
    {
        snprintf(key, sizeof(key), "k%03u", i);
        err = nkv_set(key, payload, 244);
    }
    TEST_ASSERT(err == NKV_ERR_NO_SPACE, "普通记录受容量限制");
    /* 用短记录填满剩余的普通数据容量。 */
    for (unsigned i = 0; i < 24; i++)
    {
        snprintf(key, sizeof(key), "s%03u", i);
        err = nkv_set_u32(key, i);
        if (err != NKV_OK)
        {
            break;
        }
    }
    TEST_ASSERT(err == NKV_ERR_NO_SPACE && nkv_immediate_ready(), "普通数据满时仍留有紧急键的空间");
    uint32_t erases = g_erases;
    TEST_ASSERT(nkv_set_immediate("emergency_state", payload, NKV_IMMEDIATE_MAX_VALUE) == NKV_OK && erases == g_erases,
                "新增紧急键不需要擦除");
    TEST_ASSERT(reboot() == NKV_OK && nkv_exists("emergency_state"), "普通容量耗尽后紧急值仍持久化");
}
        #endif

static void test_immediate_keys(void)
{
    static const char* const keys[]      = {"Aa", "state"};
    static const char* const duplicate[] = {"Aa", "Aa"};
    static const char* const internal[]  = {"__nkv_ver__"};
    uint8_t                  value       = 7;
    nkv_stats_t              stats;
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(reboot() == NKV_OK, "紧急键测试初始化");
    TEST_ASSERT(nkv_set_immediate_keys(keys, 2) == NKV_OK, "指定紧急键");
    TEST_ASSERT(nkv_set_immediate_keys(NULL, 1) == NKV_ERR_INVALID &&
                    nkv_set_immediate_keys(duplicate, 2) == NKV_ERR_INVALID &&
                    nkv_set_immediate_keys(internal, 1) == NKV_ERR_INVALID,
                "无效名单不替换旧名单");
    nkv_get_stats(&stats);
    TEST_ASSERT(stats.index_reserved == 2 && stats.index_free == NKV_INDEX_SIZE, "按缺失键预留索引");
    uint32_t writes = g_writes;
    TEST_ASSERT(nkv_set_immediate("BB", &value, 1) == NKV_ERR_INVALID && g_writes == writes, "同哈希非登记键也拒绝");
    TEST_ASSERT(nkv_set_immediate("Aa", &value, 1) == NKV_OK && nkv_set("state", &value, 1) == NKV_OK,
                "紧急和普通写入均可使用所属槽位");
    nkv_get_stats(&stats);
    TEST_ASSERT(stats.index_reserved == 0 && stats.index_free == NKV_INDEX_SIZE - 2, "分配槽位后释放预留计数");
    TEST_ASSERT(nkv_del("Aa") == NKV_OK, "删除登记键");
    nkv_get_stats(&stats);
    TEST_ASSERT(stats.index_reserved == 1, "删除后自动恢复预留槽");
    TEST_ASSERT(reboot() == NKV_OK && nkv_set_immediate_keys(keys, 2) == NKV_OK, "冷启动后重新登记");
    nkv_get_stats(&stats);
    TEST_ASSERT(stats.index_reserved == 1 && nkv_exists("state") && !nkv_exists("Aa"), "重启后按实际键计算");
    TEST_ASSERT(nkv_set_immediate_keys(NULL, 0) == NKV_OK && nkv_set_immediate("BB", &value, 1) == NKV_OK,
                "清空名单恢复通用紧急写入");
}

static void test_index_overflow(void)
{
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(reboot() == NKV_OK && nkv_immediate_ready(), "新片紧急写就绪");
    char key[16];
    for (uint32_t i = 0; i < NKV_INDEX_SIZE; i++)
    {
        snprintf(key, sizeof(key), "idx%u", (unsigned) i);
        TEST_ASSERT(nkv_set_u32(key, i) == NKV_OK, "填充所有用户索引项");
    }
    TEST_ASSERT(!nkv_immediate_ready(), "满表时不保证新增紧急键");
    uint32_t value  = 1234;
    uint32_t writes = g_writes;
    TEST_ASSERT(nkv_set_immediate("extra", &value, sizeof(value)) == NKV_ERR_INDEX_FULL, "紧急写也受索引上限约束");
    TEST_ASSERT(nkv_set_async("extra", &value, sizeof(value)) == NKV_OK && finish_job() == NKV_ERR_INDEX_FULL,
                "异步任务报告满表");
    EXPECT_NOTICE(NKV_JOB_SET, NKV_ERR_INDEX_FULL);
    TEST_ASSERT(g_writes == writes, "满表拒绝新键前不改 Flash");
    TEST_ASSERT(nkv_set_immediate("idx0", &value, sizeof(value)) == NKV_OK, "表满仍可更新已有键");
    TEST_ASSERT(reboot() == NKV_OK && !nkv_immediate_ready(), "重启后仍为满表");
    static const char* const extra[] = {"extra"};
    static const char* const keys[]  = {"idx0"};
    TEST_ASSERT(nkv_set_immediate_keys(extra, 1) == NKV_ERR_INDEX_FULL, "满表不能登记新键");
    TEST_ASSERT(nkv_set_immediate_keys(keys, 1) == NKV_OK && nkv_immediate_ready(), "满表仍能保证已登记键");
    TEST_ASSERT(nkv_del("idx0") == NKV_OK && nkv_immediate_ready(), "删除后保留登记键的槽位");
    nkv_batch_item_t batch[] = {
        {"idx1",  &value, sizeof(value)},
        {"extra", &value, sizeof(value)}
    };
    writes = g_writes;
    TEST_ASSERT(nkv_set_u32("extra", value) == NKV_ERR_INDEX_FULL && nkv_set_multi(batch, 2) == NKV_ERR_INDEX_FULL &&
                    writes == g_writes,
                "普通写与批写都不能抢占预留槽位");
    uint32_t out = 0;
    TEST_ASSERT(nkv_get_u32("idx1", &out) == NKV_OK && out == 1, "批写预检失败没有改动第一项");
    TEST_ASSERT(nkv_set_immediate("idx0", &value, sizeof(value)) == NKV_OK && reboot() == NKV_OK &&
                    nkv_get_u32("idx0", &out) == NKV_OK && out == value,
                "预留槽位可用于紧急新建");
    EXPECT_SILENT();
}
    #endif

int main(void)
{
    #if NKV_JOB_CALLBACK_ENABLE
    nkv_set_job_callback(on_job);
    #endif
    #if NKV_INCREMENTAL_GC
    test_gc_request();
    #endif
    #if NKV_ASYNC_ENABLE
    test_async();
    #endif
    #if NKV_ASYNC_ENABLE && NKV_IMMEDIATE_ENABLE
    test_immediate();
        #if NKV_INDEX_SIZE >= 32
    test_live_reserve();
        #endif
    test_immediate_keys();
    test_index_overflow();
    #endif
    printf("NanoKV jobs: PASS=%u, FAIL=%u\n", (unsigned) g_test_pass, (unsigned) g_test_fail);
    return g_test_fail ? -1 : 0;
}

#endif
