/**
 * @file NanoKV_mount_test.c
 * @brief 验证同步和异步挂载、空间统计以及不同写入对齐下的换区恢复。
 */

#include "NanoKV.h"

#include <stdio.h>
#include <string.h>

#define FLASH_BASE  0x08080000u
#define SECTOR_SIZE 4096u

typedef enum
{
    CUT_NONE,
    CUT_KEY_LEN,
    CUT_HEADER,
    CUT_DATA,
    CUT_VALID,
    CUT_ERASE,
    CUT_COMMIT
} cut_t;

static cut_t    g_cut;
static uint8_t  g_flash[2 * SECTOR_SIZE];
static uint8_t  g_align;
static uint32_t g_fail_offset = UINT32_MAX;
#if NKV_ASYNC_ENABLE
static uint32_t g_read_bytes;
#endif
static uint32_t g_changes, g_test_pass, g_test_fail;

#define TEST_ASSERT(cond, msg)                                                                                         \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            printf("[FAIL] %s (line %d, align=%u)\n", msg, __LINE__, (unsigned) g_align);                              \
            g_test_fail++;                                                                                             \
            return;                                                                                                    \
        }                                                                                                              \
        g_test_pass++;                                                                                                 \
    }                                                                                                                  \
    while (0)

static uint8_t in_range(uint32_t offset, uint32_t len)
{
    return offset < sizeof(g_flash) && len <= sizeof(g_flash) - offset;
}

static int mock_flash_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    uint32_t offset = addr - FLASH_BASE;
    if (!in_range(offset, len))
    {
        return -1;
    }
#if NKV_ASYNC_ENABLE
    g_read_bytes += len;
#endif
    if (offset <= g_fail_offset && g_fail_offset - offset < len)
    {
        g_fail_offset = UINT32_MAX;
        return -1;
    }
    memcpy(buf, g_flash + offset, len);
    return 0;
}

static int mock_flash_write(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    uint32_t offset = addr - FLASH_BASE;
    g_changes++;
    if (!in_range(offset, len) || addr % g_align || len % g_align)
    {
        return -1;
    }
    for (uint32_t i = 0; i < len; i++)
    {
        if ((g_flash[offset + i] & buf[i]) != buf[i])
        {
            return -1;
        }
    }
    if (g_cut == CUT_KEY_LEN || g_cut == CUT_HEADER)
    {
        /* 只写入键长，或仅写完低端块头的数据偏移。 */
        if (g_cut == CUT_KEY_LEN)
        {
            g_flash[offset + 4] = buf[4];
        }
        else
        {
            memcpy(g_flash + offset, buf, g_align);
        }
        g_cut = CUT_NONE;
        return -1;
    }
    if ((g_cut == CUT_COMMIT && offset % SECTOR_SIZE == NKV_AREA_HDR_SIZE - g_align) ||
        (g_cut == CUT_DATA && offset % SECTOR_SIZE > SECTOR_SIZE / 2) ||
        (g_cut == CUT_VALID && len == g_align && buf[0] == 0))
    {
        memcpy(g_flash + offset, buf, len / 2);
        g_cut = CUT_NONE;
        return -1;
    }
    memcpy(g_flash + offset, buf, len);
    return 0;
}

static int mock_flash_erase(uint32_t addr)
{
    uint32_t offset = addr - FLASH_BASE;
    g_changes++;
    if (!in_range(offset, SECTOR_SIZE) || offset % SECTOR_SIZE)
    {
        return -1;
    }
    if (g_cut == CUT_ERASE)
    {
        memset(g_flash + offset, 0xff, SECTOR_SIZE / 2);
        g_cut = CUT_NONE;
        return -1;
    }
    memset(g_flash + offset, 0xff, SECTOR_SIZE);
    return 0;
}

static nkv_err_t configure_flash(uint8_t align)
{
    g_align = align;
    const nkv_flash_ops_t ops =
        {mock_flash_read, mock_flash_write, mock_flash_erase, FLASH_BASE, SECTOR_SIZE, 2, align};
    return nkv_internal_init(&ops);
}

static nkv_err_t reboot(uint8_t align)
{
    nkv_err_t err = configure_flash(align);
    return err == NKV_OK ? nkv_scan() : err;
}

static void test_blank_detection(void)
{
    memset(g_flash, 0xff, sizeof(g_flash));
    g_changes = 0;
    /* 两个扇区的头部均为空，必须读到末尾才能确认允许初始化。 */
    g_fail_offset = sizeof(g_flash) - 1;
    nkv_err_t err = reboot(4);
    TEST_ASSERT(err == NKV_ERR_FLASH && g_fail_offset == UINT32_MAX && !g_changes, "读故障不得触发写入或擦除");
    g_flash[sizeof(g_flash) - 1] = 0;
    TEST_ASSERT(reboot(4) == NKV_ERR_INVALID && !g_changes, "拒绝自动格式化非空的未知介质");
    g_flash[sizeof(g_flash) - 1] = 0xff;
    TEST_ASSERT(reboot(4) == NKV_OK && g_changes, "空片自动初始化为新格式");
}

#if NKV_ASYNC_ENABLE
/* 任务完成前不能提前就绪，也不能把整区扫描挤在同一轮。 */
static uint32_t finish_scan(void)
{
    uint32_t steps = 0;
    while (nkv_is_busy() && steps < SECTOR_SIZE)
    {
        uint32_t reads   = g_read_bytes;
        uint32_t changes = g_changes;
        if (nkv_is_ready() || nkv_get_job_result() != NKV_ERR_BUSY)
        {
            return 0;
        }
        nkv_task();
        if (g_read_bytes - reads >= SECTOR_SIZE || g_changes - changes > 1)
        {
            return 0;
        }
        steps++;
    }
    return nkv_is_busy() ? 0 : steps;
}

static void test_async_mount(void)
{
    TEST_ASSERT(nkv_scan_async() == NKV_ERR_INVALID && !nkv_is_busy(), "尚未配置 Flash 时拒绝异步挂载");
    memset(g_flash, 0xff, sizeof(g_flash));
    g_read_bytes = g_changes = 0;
    TEST_ASSERT(configure_flash(4) == NKV_OK && !nkv_is_ready(), "配置 Flash 后尚未就绪");
    TEST_ASSERT(nkv_scan_async() == NKV_OK && nkv_is_busy() && !g_read_bytes && !g_changes, "受理扫描时不访问 Flash");
    TEST_ASSERT(nkv_scan_async() == NKV_ERR_BUSY && nkv_set_u32("mode", 1) == NKV_ERR_BUSY, "扫描时拒绝抢占");
    TEST_ASSERT(nkv_format() == NKV_ERR_BUSY && !g_changes, "初始化中拒绝格式化");
    TEST_ASSERT(finish_scan() > 3 && nkv_is_ready() && nkv_get_job_result() == NKV_OK, "分步识别空片并完成建区");
    TEST_ASSERT(g_read_bytes >= sizeof(g_flash) && g_changes, "完整检查空片后再创建区头");

    TEST_ASSERT(nkv_set_u32("mode", 42) == NKV_OK, "保存第一条记录");
    g_cut = CUT_VALID;
    TEST_ASSERT(nkv_set_u32("mode", 43) == NKV_ERR_FLASH && g_cut == CUT_NONE, "中断更新的提交标志");
    TEST_ASSERT(configure_flash(4) == NKV_OK, "模拟重启");
    uint32_t changes = g_changes;
    /* 读完第一项才失败，检查半张索引不会提前发布。 */
    g_fail_offset = NKV_AREA_HDR_SIZE + 16;
    TEST_ASSERT(nkv_scan_async() == NKV_OK && finish_scan() >= 4, "非空区按块头分步扫描");
    TEST_ASSERT(g_fail_offset == UINT32_MAX && nkv_get_job_result() == NKV_ERR_FLASH && !nkv_is_ready(),
                "第二条块头读失败后保持未就绪");
    uint32_t value;
    TEST_ASSERT(nkv_get_u32("mode", &value) != NKV_OK, "不能读取失败扫描留下的部分索引");
    TEST_ASSERT(nkv_scan_async() == NKV_OK && finish_scan() >= 4 && nkv_get_job_result() == NKV_OK && nkv_is_ready(),
                "无需重新配置驱动即可重试异步扫描");
    TEST_ASSERT(g_changes == changes && nkv_get_u32("mode", &value) == NKV_OK && value == 42, "保留旧值，挂载未写擦");
    nkv_stats_t stats;
    nkv_get_stats(&stats);
    TEST_ASSERT(stats.valid_entries == 1 && stats.live_bytes == 28 && !stats.writable_bytes &&
                    stats.used_bytes == SECTOR_SIZE && stats.garbage_bytes == SECTOR_SIZE - NKV_AREA_HDR_SIZE - 28,
                "半写封尾，重试后索引与空间统计无重复");
    TEST_ASSERT(nkv_set_u32("mode", 44) == NKV_OK && reboot(4) == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK &&
                    value == 44,
                "异步恢复后可继续写入并同步重启");
}
#endif

static void test_explicit_format(void)
{
    /* 旧格式的扇区头不能被当作空片或新格式处理。 */
    const uint8_t header[] = {0x56, 0x4b, 0x01, 0x00};
    memset(g_flash, 0xff, sizeof(g_flash));
    memcpy(g_flash, header, sizeof(header));
    g_changes = 0;
    TEST_ASSERT(reboot(4) == NKV_ERR_INVALID && !g_changes, "拒绝旧格式并保留原数据");
    TEST_ASSERT(nkv_format() == NKV_OK && g_changes, "显式格式化旧介质");
    TEST_ASSERT(nkv_set_u32("mode", 42) == NKV_OK, "格式化后允许写入");
    uint32_t value;
    TEST_ASSERT(reboot(4) == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK && value == 42, "格式化后正常重启");
}

static void test_partial_record(cut_t cut)
{
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(reboot(4) == NKV_OK && nkv_set_u32("mode", 42) == NKV_OK, "写入首条记录");
    g_cut = cut;
    TEST_ASSERT(nkv_set_u32("mode", 43) == NKV_ERR_FLASH && g_cut == CUT_NONE, "追加时中断块头、数据或提交标志");
    uint32_t value;
    TEST_ASSERT(reboot(4) == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK && value == 42, "忽略半写记录");
    /* 下一次写入应先换区，不能复用任一端的半写地址。 */
    TEST_ASSERT(nkv_set_u32("x", 1) == NKV_OK && nkv_get_instance()->gc_count == 1, "封尾并换区后追加");
    TEST_ASSERT(reboot(4) == NKV_OK && nkv_get_u32("x", &value) == NKV_OK && value == 1, "再次重启保留新键");
    TEST_ASSERT(nkv_get_u32("mode", &value) == NKV_OK && value == 42, "原键仍可读");
}

static void test_space_stats(void)
{
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(reboot(4) == NKV_OK && nkv_is_ready(), "同步启动后已就绪");
    nkv_stats_t stats;
    nkv_get_stats(&stats);
    uint32_t immediate_size = 0, reserve = 0;
#if NKV_IMMEDIATE_ENABLE
    immediate_size = nkv_record_size(NKV_MAX_KEY_LEN - 1, NKV_IMMEDIATE_MAX_VALUE);
    reserve        = immediate_size < NKV_IMMEDIATE_RESERVE ? NKV_IMMEDIATE_RESERVE : immediate_size;
#endif
    TEST_ASSERT(stats.total_bytes == SECTOR_SIZE && stats.used_bytes == NKV_AREA_HDR_SIZE &&
                    stats.free_bytes == SECTOR_SIZE - NKV_AREA_HDR_SIZE && !stats.garbage_bytes && !stats.live_bytes,
                "空片仅区头占用空间");
    TEST_ASSERT(stats.reserved_bytes == reserve && stats.writable_bytes + reserve + 16 == stats.free_bytes,
                "可写空间扣除一个空白块头及紧急配额");
    TEST_ASSERT(stats.live_limit + nkv_record_size(NKV_MAX_KEY_LEN - 1, NKV_MAX_VALUE_LEN) + immediate_size ==
                    stats.writable_bytes,
                "存活上限另扣最大记录和紧急记录迁移空间");
    TEST_ASSERT(stats.index_free == NKV_INDEX_SIZE && !stats.index_reserved && !stats.integrity_errors &&
                    !stats.inconsistent_entries,
                "空片索引和异常统计");

    /* 4 字节对齐时，4 字节键 + 4 字节值 + CRC 占 12 字节，另计 16 字节块头。 */
    TEST_ASSERT(nkv_set_u32("mode", 1) == NKV_OK && nkv_set_u32("flag", 7) == NKV_OK &&
                    nkv_set_u32("mode", 2) == NKV_OK,
                "写入两个键和一个历史版本");
    nkv_get_stats(&stats);
    TEST_ASSERT(stats.index_free == NKV_INDEX_SIZE - 2 && stats.live_bytes == 56 && stats.garbage_bytes == 28,
                "历史版本可回收，更新不占额外索引");
    TEST_ASSERT(stats.used_bytes == NKV_AREA_HDR_SIZE + 84 && stats.used_bytes + stats.free_bytes == SECTOR_SIZE &&
                    stats.writable_bytes + reserve + 16 == stats.free_bytes,
                "双向空间收支相符");
#if NKV_INCREMENTAL_GC
    TEST_ASSERT(nkv_gc_step(1) && nkv_gc_active(), "开始分步 GC");
    uint8_t saw_progress = 0;
    for (uint8_t step = 0; step < 32 && nkv_gc_active(); step++)
    {
        uint16_t previous = stats.gc_done;
        nkv_get_stats(&stats);
        TEST_ASSERT(stats.gc_total == 2 && stats.gc_done >= previous && stats.gc_done <= stats.gc_total,
                    "迁移计数按当前有效记录递增");
        if (stats.gc_done == 1)
        {
            saw_progress = 1;
        }
        nkv_task();
    }
    nkv_get_stats(&stats);
    TEST_ASSERT(!nkv_is_busy() && saw_progress && stats.gc_count == 1 && nkv_get_job_result() == NKV_OK,
                "至少观察到一次 GC 中间进度，且换区完成");
    TEST_ASSERT(!stats.gc_done && !stats.gc_total && !stats.garbage_bytes && stats.live_bytes == 56 &&
                    stats.used_bytes == NKV_AREA_HDR_SIZE + 56,
                "换区后进度清零，只保留最新值");
#endif
    uint32_t garbage = stats.garbage_bytes;
    TEST_ASSERT(nkv_del("flag") == NKV_OK && reboot(4) == NKV_OK, "删除后重新挂载");
    nkv_get_stats(&stats);
    TEST_ASSERT(stats.live_bytes == 28 && stats.garbage_bytes == garbage + 28 + 24 &&
                    stats.index_free == NKV_INDEX_SIZE - 1,
                "旧值和删除记录均可回收，索引已释放");
}

#if NKV_INCREMENTAL_GC
/* 无需回收时 gc_step 也返回 0，不能只看返回值和上次任务结果。 */
static uint8_t swap_completed(void)
{
    nkv_stats_t before, after;
    nkv_get_stats(&before);
    if (nkv_gc_step(UINT8_MAX) || nkv_get_job_result() != NKV_OK)
    {
        return 0;
    }
    nkv_get_stats(&after);
    return after.active_sector != before.active_sector && after.sector_seq == before.sector_seq + 1 &&
           after.gc_count == before.gc_count + 1;
}

static void test_source_read_failure(void)
{
    /* 源端驱动读取失败时没有可靠的原始字节，不能按单个坏值隔离。 */
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(reboot(4) == NKV_OK && nkv_set_u32("mode", 1) == NKV_OK && nkv_set_u32("mode", 2) == NKV_OK,
                "产生可回收的旧值");
    nkv_stats_t before, after;
    nkv_get_stats(&before);
    g_fail_offset = nkv_get_instance()->data_offset + 4;
    TEST_ASSERT(!nkv_gc_step(UINT8_MAX) && g_fail_offset == UINT32_MAX && nkv_get_job_result() == NKV_ERR_FLASH,
                "源记录读取失败时中止换区");
    nkv_get_stats(&after);
    TEST_ASSERT(nkv_is_ready() && !after.inconsistent_entries && !after.integrity_errors &&
                    after.active_sector == before.active_sector && after.gc_count == before.gc_count,
                "驱动错误不计为 CRC 不一致，保持原区可用");
    uint32_t value;
    TEST_ASSERT(reboot(4) == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK && value == 2, "重启后最新值可读");
    nkv_get_stats(&after);
    TEST_ASSERT(after.sector_seq == before.sector_seq && swap_completed(), "目标区未提交，读故障恢复后允许重试");
}

static void test_partial_swap(cut_t cut)
{
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(reboot(4) == NKV_OK, "换区前初始化");
    /* 让待擦除区后半段也含有数据。 */
    uint32_t used = 0;
    while (used <= SECTOR_SIZE / 2)
    {
        TEST_ASSERT(nkv_set_u32("mode", used) == NKV_OK, "填充前一代");
        nkv_get_usage(&used, NULL);
    }
    TEST_ASSERT(swap_completed(), "完成首次换区");
    TEST_ASSERT(nkv_set_u32("mode", 42) == NKV_OK, "更新当前一代");
    nkv_stats_t before, after;
    nkv_get_stats(&before);
    g_cut = cut;
    TEST_ASSERT(!nkv_gc_step(UINT8_MAX) && g_cut == CUT_NONE && nkv_get_job_result() == NKV_ERR_FLASH,
                "换区中断后任务报告失败");
    #if NKV_ASYNC_ENABLE
    TEST_ASSERT(configure_flash(4) == NKV_OK && nkv_scan_async() == NKV_OK && finish_scan() >= 4 && nkv_is_ready() &&
                    nkv_get_job_result() == NKV_OK,
                "中断换区后异步挂载");
    #else
    TEST_ASSERT(reboot(4) == NKV_OK, "中断换区后同步挂载");
    #endif
    nkv_get_stats(&after);
    TEST_ASSERT(before.sector_seq == after.sector_seq && before.active_sector == after.active_sector,
                "半擦除或半提交的目标区不可生效");
    uint32_t value;
    TEST_ASSERT(nkv_get_u32("mode", &value) == NKV_OK && value == 42, "保留原区最新值");
    TEST_ASSERT(swap_completed(), "可重试换区");
    TEST_ASSERT(reboot(4) == NKV_OK && nkv_get_u32("mode", &value) == NKV_OK && value == 42, "重试后数据完好");
    nkv_get_stats(&after);
    TEST_ASSERT(after.active_sector != before.active_sector && after.sector_seq == before.sector_seq + 1,
                "重试后重新挂载已提交的新区");
}
#endif

static void test_alignment(uint8_t align)
{
    memset(g_flash, 0xff, sizeof(g_flash));
    TEST_ASSERT(reboot(align) == NKV_OK, "初始化非零基地址的 Flash");
    TEST_ASSERT(nkv_set_u32("cold", 42) == NKV_OK, "写入低频键");

    uint8_t payload[247];
    for (uint8_t i = 1; i <= 24; i++)
    {
        memset(payload, i, sizeof(payload));
        TEST_ASSERT(nkv_set("hot", payload, sizeof(payload)) == NKV_OK, "连续覆盖非对齐长度的值");
    }
    nkv_stats_t stats;
    nkv_get_stats(&stats);
    TEST_ASSERT(stats.gc_count > 0, "已完成换区");
    TEST_ASSERT(reboot(align) == NKV_OK, "重新挂载新格式");
    uint32_t value;
    uint8_t  data[sizeof(payload)], len;
    TEST_ASSERT(nkv_get_u32("cold", &value) == NKV_OK && value == 42, "换区后低频键未丢失");
    TEST_ASSERT(nkv_get("hot", data, sizeof(data), &len) == NKV_OK && len == sizeof(payload) &&
                    memcmp(payload, data, len) == 0,
                "换区后保留最新值");
}

int main(void)
{
#if NKV_ASYNC_ENABLE
    test_async_mount();
#endif
    test_space_stats();
    test_blank_detection();
    test_explicit_format();
    test_partial_record(CUT_KEY_LEN);
    test_partial_record(CUT_HEADER);
    test_partial_record(CUT_DATA);
    test_partial_record(CUT_VALID);
#if NKV_INCREMENTAL_GC
    test_source_read_failure();
    test_partial_swap(CUT_ERASE);
    test_partial_swap(CUT_COMMIT);
#endif
    for (uint8_t align = 2; align <= 32; align *= 2)
    {
        test_alignment(align);
    }
    printf("NanoKV mount: PASS=%u, FAIL=%u\n", (unsigned) g_test_pass, (unsigned) g_test_fail);
    return g_test_fail ? -1 : 0;
}
