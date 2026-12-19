/**
 * @file unity_config.h
 * @brief Unity 测试框架配置 — 桌面主机测试环境
 * @note  用于 NanoKV 模块在 macOS、Windows 或 Linux 主机上的单元测试，
 *        交叉编译到 Cortex-M 时需替换输出宏为串口驱动。
 */

#ifndef UNITY_CONFIG_H
#define UNITY_CONFIG_H

/* 使用 Unity 根据目标平台探测的整数和指针宽度。 */

/* ---- 裁剪选项（减小代码体积）---- */
#define UNITY_EXCLUDE_DOUBLE
#define UNITY_EXCLUDE_FLOAT_PRINT

/* ---- 桌面环境使用 stdout 输出 ---- */
/* 嵌入式目标替换为：
 *   #include "uart.h"
 *   #define UNITY_OUTPUT_CHAR(a)  UART_PutChar(a)
 *   #define UNITY_OUTPUT_START()  UART_Init(115200U)
 *   #define UNITY_OUTPUT_FLUSH()  UART_Flush()
 */

/* ---- 行尾符 ---- */
#define UNITY_PRINT_EOL()                                                                                              \
    do                                                                                                                 \
    {                                                                                                                  \
        UNITY_OUTPUT_CHAR('\r');                                                                                       \
        UNITY_OUTPUT_CHAR('\n');                                                                                       \
    }                                                                                                                  \
    while (0)

#endif /* UNITY_CONFIG_H */
