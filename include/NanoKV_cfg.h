/**
 * @file NanoKV_cfg.h
 * @brief NanoKV 配置文件
 * @note 所有可配置参数：键值长度、缓存、GC策略
 */

#ifndef __NANOKV_CFG_H
#define __NANOKV_CFG_H

/* 键值长度配置 */
#define NKV_MAX_KEY_LEN   16  /* 键名缓冲区字节数，含末尾空字符 */
#define NKV_MAX_VALUE_LEN 255 /* 最大值长度(字节)，受限于uint8_t */

/* 版本自动更新配置 */
#define NKV_SETTING_VER 1 /* 配置版本号，增加新默认参数时需递增此值 */

/* 完整地址表，另留一个槽给内部版本键。表满后新增用户键返回 NKV_ERR_INDEX_FULL。 */
#ifndef NKV_INDEX_SIZE
    #define NKV_INDEX_SIZE 64
#endif

/* LFU 可选，只有频繁重复读少量热点值才需要额外缓存。 */
#ifndef NKV_CACHE_ENABLE
    #define NKV_CACHE_ENABLE 0
#endif
#define NKV_CACHE_SIZE 4

/* 手动分步回收和可选的单任务异步写入 */
#ifndef NKV_INCREMENTAL_GC
    #define NKV_INCREMENTAL_GC 1
#endif
#ifndef NKV_ASYNC_ENABLE
    #define NKV_ASYNC_ENABLE 0
#endif
#ifndef NKV_JOB_CALLBACK_ENABLE
    #define NKV_JOB_CALLBACK_ENABLE 0 /* 异步请求及显式 GC 完成后统一通知 */
#endif
#ifndef NKV_IMMEDIATE_ENABLE
    #define NKV_IMMEDIATE_ENABLE 0
#endif
#ifndef NKV_IMMEDIATE_RESERVE
    #define NKV_IMMEDIATE_RESERVE 68
#endif
#ifndef NKV_IMMEDIATE_MAX_VALUE
    #define NKV_IMMEDIATE_MAX_VALUE 32
#endif

/* 可靠性配置 */
#ifndef NKV_VERIFY_ON_WRITE
    #define NKV_VERIFY_ON_WRITE 0 /* 普通和紧急追加逐次回读，与 GC 共用校验缓冲区 */
#endif
#ifndef NKV_VERIFY_ON_GC
    #define NKV_VERIFY_ON_GC 1 /* 逐次回读目标区的写入内容，含整区提交标志 */
#endif
#ifndef NKV_ISOLATE_CORRUPT
    #define NKV_ISOLATE_CORRUPT 1 /* 可识别键名时保留损坏值及原 CRC，其余键继续迁移 */
#endif
#ifndef NKV_VERIFY_ON_READ
    #define NKV_VERIFY_ON_READ 1
#endif
#ifndef NKV_SKIP_UNCHANGED
    #define NKV_SKIP_UNCHANGED 1
#endif

/* 命名空间配置 */
#ifndef NKV_NS_ENABLE
    #define NKV_NS_ENABLE 1
#endif
#define NKV_NS_SEPARATOR    ':' /* 命名空间分隔符 */
#define NKV_NS_MAX_LEN      8   /* 命名空间缓冲区字节数，含末尾空字符 */
#define NKV_NS_DELETE_BATCH 4   /* 分批删除时暂存的键名数 */

/* 打印调试配置 */
#ifndef NKV_DEBUG_ENABLE
    #define NKV_DEBUG_ENABLE 1
#endif

#if NKV_DEBUG_ENABLE
    #include <stdio.h>
    #ifndef NKV_PRINTF
        #define NKV_PRINTF(...) printf(__VA_ARGS__)
    #endif
    #ifndef NKV_LOG_I
        #define NKV_LOG_I(...)                                                                                         \
            do                                                                                                         \
            {                                                                                                          \
                NKV_PRINTF("[NanoKV][I] " __VA_ARGS__);                                                                \
                NKV_PRINTF("\n");                                                                                      \
            }                                                                                                          \
            while (0)
    #endif
    #ifndef NKV_LOG_E
        #define NKV_LOG_E(...)                                                                                         \
            do                                                                                                         \
            {                                                                                                          \
                NKV_PRINTF("[NanoKV][E] " __VA_ARGS__);                                                                \
                NKV_PRINTF("\n");                                                                                      \
            }                                                                                                          \
            while (0)
    #endif
#else
    #ifndef NKV_PRINTF
        #define NKV_PRINTF(...) ((void) 0)
    #endif
    #ifndef NKV_LOG_I
        #define NKV_LOG_I(...) ((void) 0)
    #endif
    #ifndef NKV_LOG_E
        #define NKV_LOG_E(...) ((void) 0)
    #endif
#endif


#ifndef NKV_ASSERT
    #ifdef NDEBUG
        #define NKV_ASSERT(expr) ((void) 0) /* Release模式禁用断言 */
    #else
        #define NKV_ASSERT(expr)                                                                                       \
            do                                                                                                         \
            {                                                                                                          \
                if (!(expr))                                                                                           \
                {                                                                                                      \
                    NKV_LOG_E("ASSERT FAILED: (%s) at %s:%d", #expr, __FILE__, __LINE__);                              \
                    while (1)                                                                                          \
                        ;                                                                                              \
                }                                                                                                      \
            }                                                                                                          \
            while (0)
    #endif
#endif

#endif /* __NANOKV_CFG_H */
