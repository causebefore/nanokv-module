#include "NanoKV_port.h"
#include "NanoLog.h"

/* 仅验证链接。沿用默认分区和驱动入口，不访问真实板卡。 */
int main(void)
{
    nkv_flash_ops_t log_ops = nkv_port_log_ops();
    uint32_t        value   = 1;

    if (nkv_init() != NKV_OK || nlog_init(&log_ops) != NKV_OK)
    {
        return 1;
    }
    if (nkv_set("boot", &value, sizeof(value)) != NKV_OK || nkv_get("boot", &value, sizeof(value), NULL) != NKV_OK)
    {
        return 1;
    }
    return nlog_write(NLOG_LEVEL_INFO, 0, (const uint8_t*) "boot", 4) != NKV_OK;
}
