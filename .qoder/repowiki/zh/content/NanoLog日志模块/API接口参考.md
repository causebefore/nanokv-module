# API接口参考

<cite>
**本文引用的文件列表**
- [NanoLog.h](file://NanoLog.h)
- [NanoLog.c](file://NanoLog.c)
- [NanoLog_test.c](file://NanoLog_test.c)
- [README.md](file://README.md)
- [NanoKV.h](file://NanoKV.h)
</cite>

## 目录
1. [简介](#简介)
2. [项目结构](#项目结构)
3. [核心组件](#核心组件)
4. [架构总览](#架构总览)
5. [详细组件分析](#详细组件分析)
6. [依赖关系分析](#依赖关系分析)
7. [性能考量](#性能考量)
8. [故障排查指南](#故障排查指南)
9. [结论](#结论)
10. [附录](#附录)

## 简介
本文件为 NanoLog 日志模块的API接口参考文档，面向希望在嵌入式MCU环境中使用环形缓冲日志的开发者。NanoLog 提供零动态分配、掉电安全、CRC校验、多扇区环形缓冲与迭代遍历能力，适用于Flash存储的日志记录场景。

## 项目结构
- NanoLog 模块位于仓库根目录，包含头文件与实现文件，以及配套测试文件。
- README 提供快速开始、硬件适配与基本使用示例。
- NanoLog 依赖 NanoKV 的Flash操作接口类型定义，但其初始化与使用直接通过 nkv_flash_ops_t 结构传入。

```mermaid
graph TB
subgraph "应用层"
APP["应用代码"]
end
subgraph "NanoLog"
H["NanoLog.h<br/>公共API与数据结构"]
C["NanoLog.c<br/>实现"]
T["NanoLog_test.c<br/>测试用例"]
end
subgraph "Flash抽象层"
KVH["NanoKV.h<br/>nkv_flash_ops_t等类型"]
end
APP --> H
H --> C
C --> KVH
T --> H
T --> C
```

图表来源
- [NanoLog.h:112-131](file://NanoLog.h#L112-L131)
- [NanoLog.c:101-241](file://NanoLog.c#L101-L241)
- [NanoKV.h:87-97](file://NanoKV.h#L87-L97)

章节来源
- [README.md:29-52](file://README.md#L29-L52)
- [NanoLog.h:18-137](file://NanoLog.h#L18-L137)
- [NanoLog.c:15-576](file://NanoLog.c#L15-L576)

## 核心组件
- 初始化与格式化
  - nlog_init(const nkv_flash_ops_t* ops): 初始化并扫描恢复，若无有效扇区则自动格式化。
  - nlog_format(void): 清空并格式化全部日志扇区，写入首个扇区头。
- 日志写入
  - nlog_write(nlog_level_t level, uint32_t timestamp, const void* data, uint8_t len): 写入一条日志，支持变长数据，内部进行两阶段提交与CRC校验。
- 迭代器
  - nlog_iter_init(nlog_iter_t* iter): 初始化迭代器，从最旧到最新遍历。
  - nlog_iter_next(nlog_iter_t* iter, nlog_entry_info_t* info): 获取下一条有效日志元信息。
  - nlog_iter_read(const nlog_entry_info_t* info, void* buf, uint8_t size): 读取日志数据内容。
- 统计查询
  - nlog_get_stats(nlog_stats_t* stats): 返回当前有效条目数、已用字节、总字节、扇区数与下一条序列号。
- 实例访问（仅测试）
  - nlog_get_instance(void): 返回内部全局实例指针（仅供测试）。

章节来源
- [NanoLog.h:114-131](file://NanoLog.h#L114-L131)
- [NanoLog.c:101-576](file://NanoLog.c#L101-L576)

## 架构总览
NanoLog 以“扇区”为单位组织日志，采用多扇区环形缓冲（FIFO）策略，写入时先写入“WRITING”状态，再原子性更新为“VALID”，保证掉电安全。日志条目包含状态、全局序号、时间戳、级别、数据长度与数据，并在条目末尾附加CRC16校验。

```mermaid
graph TB
subgraph "Flash扇区"
S0["扇区0"]
S1["扇区1"]
S2["扇区2"]
S3["扇区3"]
end
subgraph "日志条目"
E1["条目1"]
E2["条目2"]
EW["条目(WRITING)"]
EV["条目(VALID)"]
EC["条目(CRC16)"]
end
S0 --> E1
S0 --> E2
S0 --> EW
EW --> EV
EV --> EC
S1 --> E1
S2 --> E2
S3 --> EC
```

图表来源
- [NanoLog.c:278-358](file://NanoLog.c#L278-L358)
- [NanoLog.c:462-510](file://NanoLog.c#L462-L510)

## 详细组件分析

### 初始化与格式化 API
- nlog_init(const nkv_flash_ops_t* ops)
  - 功能：验证Flash操作回调与参数合法性；扫描所有扇区，确定活动扇区与最旧扇区；恢复写入偏移与全局序号；若无有效扇区则调用 nlog_format()。
  - 参数：
    - ops: 指向 nkv_flash_ops_t 的结构体指针，必须包含 read、write、erase 函数指针，且 sector_count ≥ 2，align 为2的幂且不超过32。
  - 返回值：NKV_OK 表示成功；NKV_ERR_INVALID 表示参数非法；NKV_ERR_FLASH 表示Flash操作失败。
  - 错误处理：参数校验失败立即返回非法；扫描过程中读取失败或扇区头不合法则跳过；若无有效扇区则进入格式化流程。
  - 使用要点：
    - 必须在调用任何写入或迭代API之前完成初始化。
    - 若Flash初始状态为全0xFF，nlog_init 将自动格式化。
    - 初始化成功后，内部实例被标记为已初始化，后续写入偏移与序列号可正确推进。
- nlog_format(void)
  - 功能：擦除所有扇区并写入首个扇区头，重置全局状态（活动扇区、序列号、写入偏移、最旧扇区）。
  - 返回值：NKV_OK 表示成功；NKV_ERR_FLASH 表示擦除或写入失败。
  - 使用要点：通常在首次使用或需要清空日志时调用；也可在nlog_init发现无有效扇区时自动触发。

章节来源
- [NanoLog.c:101-241](file://NanoLog.c#L101-L241)
- [NanoLog.c:243-276](file://NanoLog.c#L243-L276)
- [NanoKV.h:87-97](file://NanoKV.h#L87-L97)

### 日志写入 API
- nlog_write(nlog_level_t level, uint32_t timestamp, const void* data, uint8_t len)
  - 功能：写入一条日志，支持零长度数据；当扇区容量不足时触发扇区轮转（FIFO淘汰最旧扇区）；采用两阶段提交（WRITING→VALID）与CRC16校验。
  - 参数：
    - level: 日志级别，取值为 NLOG_LEVEL_DEBUG、NLOG_LEVEL_INFO、NLOG_LEVEL_WARN、NLOG_LEVEL_ERROR。
    - timestamp: 时间戳，由用户自定义含义（如秒、毫秒）。
    - data: 日志数据指针；当 len>0 时 data 必须非空；当 len=0 时 data 可为NULL。
    - len: 数据长度，最大为 NLOG_MAX_DATA_LEN（200字节）。
  - 返回值：NKV_OK 表示成功；NKV_ERR_INVALID 表示参数非法；NKV_ERR_FLASH 表示Flash操作失败。
  - 写入流程：
    1) 参数校验与条目大小计算。
    2) 若当前扇区剩余空间不足，计算下一个扇区索引，擦除并写入新扇区头，更新活动扇区与序列号。
    3) 构造条目头（含状态、序号、时间戳、级别、数据长度），复制数据，计算CRC并写入Flash。
    4) 两阶段提交：先写入状态为 WRITING，再原子性更新为 VALID。
    5) 更新写入偏移与 next_seq。
  - 错误处理：初始化未完成、参数非法、Flash写入失败均返回错误；写入中断（WRITING）在迭代时会被跳过。
  - 使用要点：
    - 建议将 len 控制在合理范围内，避免接近上限导致对齐开销增大。
    - 写入前确保已调用 nlog_init()。
    - 若需要严格的时间戳单调性，应在应用层保证。

章节来源
- [NanoLog.c:278-358](file://NanoLog.c#L278-L358)
- [NanoLog.h:44-50](file://NanoLog.h#L44-L50)
- [NanoLog.h:35-38](file://NanoLog.h#L35-L38)

### 迭代器 API
- nlog_iter_init(nlog_iter_t* iter)
  - 功能：初始化迭代器，指向最旧扇区的起始位置，方向为从旧到新。
  - 参数：iter 指向 nlog_iter_t 结构体；若为NULL则直接返回。
  - 使用要点：每次遍历前调用，遍历结束后可重复使用。
- nlog_iter_next(nlog_iter_t* iter, nlog_entry_info_t* info)
  - 功能：向前推进迭代器，返回下一条有效日志的元信息（序号、时间戳、级别、数据长度、数据在Flash中的地址）。
  - 返回值：1表示找到有效条目；0表示遍历结束或遇到无效状态。
  - 处理逻辑：跳过 ERASED 状态与 WRITING 状态（写入中断），遇到扇区边界或活动扇区写入位置即停止。
- nlog_iter_read(const nlog_entry_info_t* info, void* buf, uint8_t size)
  - 功能：根据元信息读取日志数据内容。
  - 参数：
    - info: 由 nlog_iter_next 返回的条目元信息。
    - buf: 输出缓冲区。
    - size: 缓冲区大小。
  - 返回值：NKV_OK 表示成功；NKV_ERR_INVALID 表示参数非法；NKV_ERR_FLASH 表示Flash读取失败；NKV_ERR_CRC 表示CRC校验失败。
  - 读取行为：
    - 若启用读取时CRC校验（默认启用），将读取条目头、数据与CRC进行比对；否则仅读取数据。
  - 使用要点：读取前确保 info 有效；buf 大小至少等于 info->data_len；若 size 小于 data_len，只读取 size 字节。

```mermaid
sequenceDiagram
participant App as "应用"
participant Iter as "迭代器"
participant Log as "日志实例"
participant Flash as "Flash"
App->>Iter : 初始化迭代器
loop 遍历
App->>Iter : 获取下一条
Iter->>Log : 读取条目头
Log->>Flash : 读取条目头
Flash-->>Log : 返回条目头
alt 有效条目
Iter-->>App : 返回条目元信息
App->>Log : 读取数据
Log->>Flash : 读取数据
Flash-->>Log : 返回数据
Log-->>App : 返回数据
else 无效/擦除/写入中断
Iter->>Iter : 移动到下一位置
end
end
```

图表来源
- [NanoLog.c:360-460](file://NanoLog.c#L360-L460)
- [NanoLog.c:462-510](file://NanoLog.c#L462-L510)

章节来源
- [NanoLog.c:360-460](file://NanoLog.c#L360-L460)
- [NanoLog.c:462-510](file://NanoLog.c#L462-L510)
- [NanoLog.h:71-88](file://NanoLog.h#L71-L88)

### 统计查询 API
- nlog_get_stats(nlog_stats_t* stats)
  - 功能：遍历所有有效扇区与条目，统计有效条目数、已用字节数、总字节数、扇区数与下一条序列号。
  - 参数：stats 指向 nlog_stats_t 结构体；若为NULL则直接返回。
  - 返回值：无（void）。
  - 统计字段：
    - entry_count: 有效条目总数。
    - used_bytes: 已用字节数（包含条目头、数据与CRC）。
    - total_bytes: 总可用字节数（扇区大小×扇区数）。
    - sector_count: 扇区总数。
    - next_seq: 下一条日志的全局序号。
  - 使用要点：可用于监控日志空间使用、评估FIFO淘汰影响与规划日志容量。

章节来源
- [NanoLog.c:512-570](file://NanoLog.c#L512-L570)
- [NanoLog.h:90-98](file://NanoLog.h#L90-L98)

### 实例访问 API（仅测试）
- nlog_get_instance(void)
  - 功能：返回内部全局实例指针（仅供测试使用）。
  - 返回值：nlog_instance_t* 指针。
  - 使用要点：仅用于单元测试与调试，不建议在生产代码中直接使用。

章节来源
- [NanoLog.c:572-576](file://NanoLog.c#L572-L576)
- [NanoLog.h:129-130](file://NanoLog.h#L129-L130)

## 依赖关系分析
- 外部依赖
  - nkv_flash_ops_t：由上层移植层提供Flash读写擦除回调与基础参数（基址、扇区大小、扇区数量、对齐）。
  - NanoKV.h：NanoLog 复用 nkv_flash_ops_t 类型定义与 nkv_err_t 错误码。
- 内部耦合
  - 全局实例 g_nlog：维护当前活动扇区、扇区序号、写入偏移、next_seq、最旧扇区等状态。
  - 写入流程依赖 CRC16 计算与对齐宏，确保Flash对齐写入与数据完整性。
- 循环依赖
  - 无循环依赖，模块内聚度高，API边界清晰。

```mermaid
graph LR
APP["应用代码"] --> API["NanoLog API"]
API --> INST["全局实例 g_nlog"]
API --> OPS["nkv_flash_ops_t"]
OPS --> |回调| FLASH["Flash设备"]
```

图表来源
- [NanoLog.c:20](file://NanoLog.c#L20)
- [NanoKV.h:87-97](file://NanoKV.h#L87-L97)

章节来源
- [NanoLog.c:15-27](file://NanoLog.c#L15-L27)
- [NanoKV.h:87-97](file://NanoKV.h#L87-L97)

## 性能考量
- 写入性能
  - 两阶段提交与CRC计算带来额外开销，但保证原子性与完整性。
  - 对齐写入（NLOG_ALIGN）减少Flash写入次数，提高吞吐。
- 读取性能
  - 迭代器按旧到新的顺序线性扫描，适合批量读取。
  - 读取时CRC校验可选，默认启用，建议在需要强一致性时保持开启。
- 空间与容量
  - 扇区数量越多，日志容量越大；但过多扇区会增加扫描与轮转成本。
  - FIFO淘汰策略在高写入速率下可能导致早期日志丢失，应结合业务需求选择合适扇区数量。

[本节为通用性能讨论，不直接分析具体文件]

## 故障排查指南
- 初始化失败
  - 检查 nkv_flash_ops_t 是否完整提供 read/write/erase 回调，sector_count 是否≥2，align 是否为2的幂且≤32。
  - 若Flash初始状态为全0xFF，nlog_init 将自动格式化；若格式化失败，检查擦除与写入回调。
- 写入失败
  - 参数非法：len>0但data为NULL，或len>200，或未初始化。
  - Flash写入失败：检查写入回调与对齐；若处于写入中断状态，稍后重试。
- 读取失败
  - 读取时CRC校验失败：确认数据未被破坏或未被截断。
  - 读取缓冲区过小：确保 buf 大小≥data_len。
- 迭代异常
  - 遍历提前结束：可能是到达活动扇区写入位置或遇到无效状态。
  - 顺序异常：确认未手动修改Flash状态；迭代方向固定为从旧到新。

章节来源
- [NanoLog.c:101-241](file://NanoLog.c#L101-L241)
- [NanoLog.c:278-358](file://NanoLog.c#L278-L358)
- [NanoLog.c:462-510](file://NanoLog.c#L462-L510)

## 结论
NanoLog 提供了在嵌入式Flash环境下可靠、高效且零动态分配的日志能力。通过两阶段提交与CRC校验保障数据一致性，多扇区环形缓冲实现空间复用与FIFO淘汰，迭代器支持顺序遍历。建议在初始化阶段充分评估扇区数量与对齐参数，在写入时控制数据长度，并在读取时根据需要启用CRC校验。

[本节为总结性内容，不直接分析具体文件]

## 附录

### API一览与参数说明
- nlog_init(const nkv_flash_ops_t* ops)
  - 输入：Flash操作回调与参数结构体
  - 输出：NKV_OK/NKV_ERR_INVALID/NKV_ERR_FLASH
- nlog_format(void)
  - 输入：无
  - 输出：NKV_OK/NKV_ERR_FLASH
- nlog_write(level, timestamp, data, len)
  - 输入：级别、时间戳、数据指针与长度
  - 输出：NKV_OK/NKV_ERR_INVALID/NKV_ERR_FLASH
- nlog_iter_init(iter)
  - 输入：迭代器结构体指针
  - 输出：无
- nlog_iter_next(iter, info)
  - 输入：迭代器与输出信息结构体指针
  - 输出：1/0（找到/结束）
- nlog_iter_read(info, buf, size)
  - 输入：条目元信息、缓冲区与大小
  - 输出：NKV_OK/NKV_ERR_INVALID/NKV_ERR_FLASH/NKV_ERR_CRC
- nlog_get_stats(stats)
  - 输入：统计结构体指针
  - 输出：无
- nlog_get_instance(void)
  - 输入：无
  - 输出：内部实例指针（仅测试）

章节来源
- [NanoLog.h:114-131](file://NanoLog.h#L114-L131)
- [NanoLog.c:101-576](file://NanoLog.c#L101-L576)

### 使用示例与最佳实践
- 快速开始（来自README）
  - 硬件适配：在移植层实现Flash读写擦除回调，构造 nkv_flash_ops_t。
  - 初始化：调用 nlog_init(&ops)。
  - 写入日志：nlog_write(NLOG_LEVEL_INFO, timestamp, data, len)。
  - 遍历日志：nlog_iter_init(&iter) → nlog_iter_next(&iter, &info) → nlog_iter_read(&info, buf, size)。
- 最佳实践
  - 参数校验：len>0时data不可为NULL；len不得超过200字节。
  - 初始化前置：所有写入与迭代API前必须完成 nlog_init()。
  - 扇区规划：根据日志写入速率与保留周期估算所需扇区数量，避免频繁轮转。
  - CRC校验：默认启用读取时CRC校验，确保数据完整性。
  - 错误处理：对返回值进行判断，必要时重试或降级处理。

章节来源
- [README.md:54-113](file://README.md#L54-L113)
- [NanoLog_test.c:240-274](file://NanoLog_test.c#L240-L274)
- [NanoLog_test.c:276-308](file://NanoLog_test.c#L276-L308)
- [NanoLog_test.c:310-353](file://NanoLog_test.c#L310-L353)
- [NanoLog_test.c:355-390](file://NanoLog_test.c#L355-L390)
- [NanoLog_test.c:392-439](file://NanoLog_test.c#L392-L439)
- [NanoLog_test.c:441-490](file://NanoLog_test.c#L441-L490)
- [NanoLog_test.c:492-544](file://NanoLog_test.c#L492-L544)
- [NanoLog_test.c:546-594](file://NanoLog_test.c#L546-L594)
- [NanoLog_test.c:596-623](file://NanoLog_test.c#L596-L623)
- [NanoLog_test.c:625-657](file://NanoLog_test.c#L625-L657)
- [NanoLog_test.c:659-691](file://NanoLog_test.c#L659-L691)
- [NanoLog_test.c:693-715](file://NanoLog_test.c#L693-L715)
- [NanoLog_test.c:717-768](file://NanoLog_test.c#L717-L768)
- [NanoLog_test.c:770-819](file://NanoLog_test.c#L770-L819)