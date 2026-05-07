# 高级功能API

<cite>
**本文引用的文件**
- [NanoKV.h](file://NanoKV.h)
- [NanoKV.c](file://NanoKV.c)
- [NanoKV_cfg.h](file://NanoKV_cfg.h)
- [NanoKV_port.h](file://NanoKV_port.h)
- [NanoKV_port.c](file://NanoKV_port.c)
- [NanoLog.h](file://NanoLog.h)
- [NanoLog.c](file://NanoLog.c)
- [test_nanokv.c](file://test/test_nanokv.c)
- [NanoKV_test.c](file://NanoKV_test.c)
- [README.md](file://README.md)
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
本文件聚焦于NanoKV的高级功能API，围绕以下主题展开：
- 增量垃圾回收（GC）：nkv_gc_step与nkv_gc_active的手动控制、进度查询与性能影响
- 缓存管理：nkv_cache_stats与nkv_cache_clear的统计与清空能力
- 内部函数：nkv_get_instance与nkv_is_sector_valid的用途、使用场景与注意事项
- 配置与使用模式：结合测试用例给出性能监控、调试技巧与故障排查方法

## 项目结构
仓库采用“核心实现 + 配置 + 移植层 + 测试”的清晰分层：
- 核心KV引擎：NanoKV.h/c
- 配置文件：NanoKV_cfg.h
- 移植层：NanoKV_port.h/c
- 日志模块（可选）：NanoLog.h/c
- 测试：test/test_nanokv.c、NanoKV_test.c

```mermaid
graph TB
subgraph "应用层"
APP["应用代码<br/>nkv_init()/nkv_set()/nkv_get()"]
end
subgraph "移植层"
PORT["NanoKV_port.c<br/>Flash回调实现"]
end
subgraph "核心KV引擎"
API["NanoKV.h<br/>公共API"]
IMPL["NanoKV.c<br/>实现"]
CFG["NanoKV_cfg.h<br/>编译配置"]
end
subgraph "日志模块"
LOG_API["NanoLog.h"]
LOG_IMPL["NanoLog.c"]
end
APP --> PORT
PORT --> API
API --> IMPL
CFG --> IMPL
APP -. 可选 .-> LOG_API
LOG_API --> LOG_IMPL
```

图表来源
- [NanoKV.h:147-195](file://NanoKV.h#L147-L195)
- [NanoKV.c:833-1230](file://NanoKV.c#L833-L1230)
- [NanoKV_cfg.h:1-88](file://NanoKV_cfg.h#L1-L88)
- [NanoKV_port.c:53-95](file://NanoKV_port.c#L53-L95)
- [NanoLog.h:18-137](file://NanoLog.h#L18-L137)
- [NanoLog.c:1-576](file://NanoLog.c#L1-L576)

章节来源
- [README.md:29-52](file://README.md#L29-L52)

## 核心组件
- 增量GC相关API：nkv_gc_step、nkv_gc_active
- 缓存相关API：nkv_cache_stats、nkv_cache_clear
- 内部访问API：nkv_get_instance、nkv_is_sector_valid
- 默认值与版本同步：nkv_set_defaults、nkv_get_default、nkv_reset_key、nkv_reset_all
- 记录编解码：nkv_record_encode、nkv_record_read_value

章节来源
- [NanoKV.h:147-195](file://NanoKV.h#L147-L195)
- [NanoKV.c:1083-1120](file://NanoKV.c#L1083-L1120)

## 架构总览
NanoKV采用“分层架构”：
- 第1层：Flash辅助（CRC、对齐、探测）
- 第2层：记录编解码（KV条目编码/解码）
- 第3层：存储管理（索引、扇区扫描、GC、LFU缓存）
- 第4层：KV API（对外公开）

```mermaid
graph TB
subgraph "第1层：Flash辅助"
F1["CRC16计算"]
F2["对齐宏"]
F3["全FF探测"]
end
subgraph "第2层：记录编解码"
R1["nkv_record_encode"]
R2["nkv_record_read_value"]
end
subgraph "第3层：存储管理"
S1["KV索引/匹配"]
S2["扇区扫描/切换"]
S3["增量GC"]
S4["LFU缓存"]
end
subgraph "第4层：KV API"
A1["nkv_set/nkv_get/nkv_del"]
A2["nkv_gc_step/nkv_gc_active"]
A3["nkv_cache_stats/nkv_cache_clear"]
A4["nkv_get_instance/nkv_is_sector_valid"]
end
F1 --> R1
F2 --> R1
F3 --> S2
R1 --> S3
R2 --> S1
S1 --> A1
S2 --> A1
S3 --> A2
S4 --> A3
S4 --> A1
S4 --> A1
```

图表来源
- [NanoKV.c:41-94](file://NanoKV.c#L41-L94)
- [NanoKV.c:98-166](file://NanoKV.c#L98-L166)
- [NanoKV.c:265-483](file://NanoKV.c#L265-L483)
- [NanoKV.c:484-776](file://NanoKV.c#L484-L776)
- [NanoKV.c:833-1016](file://NanoKV.c#L833-L1016)
- [NanoKV.c:1083-1120](file://NanoKV.c#L1083-L1120)

## 详细组件分析

### 增量垃圾回收（GC）API
- nkv_gc_step(steps)
  - 功能：手动执行指定步数的增量GC步骤
  - 行为：若未处于GC状态且满足触发条件则自动启动；每次执行一步，返回是否仍在进行中
  - 场景：在实时系统中，将GC拆分为若干小步，避免长时间阻塞
- nkv_gc_active()
  - 功能：查询当前GC是否正在进行
  - 返回：0/1
  - 场景：配合调度器在空闲时段逐步推进GC

```mermaid
sequenceDiagram
participant App as "应用"
participant API as "nkv_gc_step"
participant Impl as "incremental_gc_step/do_incremental_gc"
participant Store as "存储层"
App->>API : 调用 nkv_gc_step(N)
API->>Impl : 若未激活且满足条件则启动增量GC
loop 每步
Impl->>Store : 读取源扇区条目
Store-->>Impl : 条目头/数据
Impl->>Store : 迁移有效条目到目标扇区
Store-->>Impl : 写入/状态更新
end
Impl-->>API : 返回是否仍在进行
API-->>App : 返回结果
```

图表来源
- [NanoKV.c:1083-1103](file://NanoKV.c#L1083-L1103)
- [NanoKV.c:679-776](file://NanoKV.c#L679-L776)

章节来源
- [NanoKV.h:176-180](file://NanoKV.h#L176-L180)
- [NanoKV.c:1083-1103](file://NanoKV.c#L1083-L1103)
- [NanoKV.c:679-776](file://NanoKV.c#L679-L776)

#### 手动GC控制与进度查询
- 手动控制
  - 在关键路径外调用nkv_gc_step(N)推进GC
  - 通过nkv_gc_active()判断是否需要继续推进
- 进度查询
  - 通过统计命中/未命中次数（见缓存统计）间接评估GC对读取的影响
  - 通过nkv_get_usage()观察使用率变化，判断GC是否缓解了空间压力

章节来源
- [NanoKV.c:1083-1103](file://NanoKV.c#L1083-L1103)
- [NanoKV.c:1075-1081](file://NanoKV.c#L1075-L1081)

#### 性能影响与权衡
- 增量GC的优势
  - 将GC开销分摊到多次写入中，降低峰值延迟
  - 在写入时触发，减少空间浪费
- 潜在代价
  - 迁移过程涉及读/写/擦除，可能影响写入吞吐
  - 需要额外的位图/状态字段维持GC状态
- 配置建议
  - NKV_GC_ENTRIES_PER_WRITE：每次写入后迁移条目数，建议1-4
  - NKV_GC_THRESHOLD_PERCENT：触发阈值，建议60-80%

章节来源
- [NanoKV_cfg.h:21-24](file://NanoKV_cfg.h#L21-L24)
- [NanoKV.c:762-776](file://NanoKV.c#L762-L776)

### 缓存API
- nkv_cache_stats(stats)
  - 功能：填充命中/未命中计数与命中率
  - 注意：命中率按总访问量计算（命中+未命中）
- nkv_cache_clear()
  - 功能：清空缓存与统计
  - 场景：格式化后、性能测试前后、调试阶段

```mermaid
flowchart TD
Start(["调用 nkv_cache_stats"]) --> Check["参数是否为空?"]
Check --> |是| End(["直接返回"])
Check --> |否| Fill["填充命中/未命中计数"]
Fill --> Total{"命中+未命中>0?"}
Total --> |是| Rate["命中率=命中/总数*100%"]
Total --> |否| Zero["命中率=0%"]
Rate --> Done(["返回"])
Zero --> Done
```

图表来源
- [NanoKV.c:1105-1120](file://NanoKV.c#L1105-L1120)

章节来源
- [NanoKV.h:111-116](file://NanoKV.h#L111-L116)
- [NanoKV.c:1105-1120](file://NanoKV.c#L1105-L1120)

#### 命中率分析与缓存策略
- 命中率指标
  - 命中率高：热点数据频繁访问，缓存收益显著
  - 命中率低：访问模式分散或缓存容量不足
- 策略建议
  - 提升缓存容量（NKV_CACHE_SIZE）或优化键分布
  - 避免在格式化/大规模写入后立即进行大量随机读取
  - 使用nkv_cache_clear()在性能测试前后统一基线

章节来源
- [NanoKV_cfg.h:17-19](file://NanoKV_cfg.h#L17-L19)
- [NanoKV_test.c:352-385](file://NanoKV_test.c#L352-L385)

### 内部函数
- nkv_get_instance()
  - 功能：返回全局实例指针，便于调试/监控内部状态
  - 场景：打印当前扇区、偏移、GC状态等
- nkv_is_sector_valid(idx)
  - 功能：检测指定扇区头魔数有效性
  - 场景：诊断扇区状态、格式化后验证

```mermaid
classDiagram
class nkv_instance_t {
+flash : nkv_flash_ops_t
+initialized : uint8_t
+active_sector : uint8_t
+sector_seq : uint16_t
+write_offset : uint32_t
+gc_src_sector : uint8_t
+gc_src_offset : uint32_t
+gc_active : uint8_t
+gc_bitmap[32] : uint8_t
+defaults : nkv_default_t*
+default_count : uint16_t
+cache : nkv_cache_t
}
class API {
+nkv_get_instance() : nkv_instance_t*
+nkv_is_sector_valid(idx) : uint8_t
}
API --> nkv_instance_t : "返回指针"
```

图表来源
- [NanoKV.h:126-145](file://NanoKV.h#L126-L145)
- [NanoKV.c:1226-1230](file://NanoKV.c#L1226-L1230)
- [NanoKV.c:301-308](file://NanoKV.c#L301-L308)

章节来源
- [NanoKV.h:168-170](file://NanoKV.h#L168-L170)
- [NanoKV.c:1226-1230](file://NanoKV.c#L1226-L1230)
- [NanoKV.c:301-308](file://NanoKV.c#L301-L308)

## 依赖关系分析
- 头文件依赖
  - NanoKV.h依赖NanoKV_cfg.h
  - NanoLog.h复用NanoKV的Flash类型与错误码
- 实现依赖
  - NanoKV.c实现依赖自身头文件与配置
  - 移植层提供Flash回调，供初始化与运行时使用
- 测试依赖
  - test_nanokv.c与NanoKV_test.c均依赖NanoKV.h与内部实现细节（如nkv_get_instance）

```mermaid
graph LR
H["NanoKV.h"] --> C["NanoKV.c"]
CFG["NanoKV_cfg.h"] --> C
PORT["NanoKV_port.c"] --> C
LOGH["NanoLog.h"] --> LOGC["NanoLog.c"]
LOGH --> C
T1["test_nanokv.c"] --> C
T2["NanoKV_test.c"] --> C
```

图表来源
- [NanoKV.h:19-195](file://NanoKV.h#L19-L195)
- [NanoKV.c:1-18](file://NanoKV.c#L1-L18)
- [NanoKV_cfg.h:1-88](file://NanoKV_cfg.h#L1-L88)
- [NanoKV_port.c:1-95](file://NanoKV_port.c#L1-L95)
- [NanoLog.h:21-28](file://NanoLog.h#L21-L28)
- [NanoLog.c:1-18](file://NanoLog.c#L1-L18)
- [test_nanokv.c:8-12](file://test/test_nanokv.c#L8-L12)
- [NanoKV_test.c:7-13](file://NanoKV_test.c#L7-L13)

章节来源
- [NanoKV.h:19-195](file://NanoKV.h#L19-L195)
- [NanoKV.c:1-18](file://NanoKV.c#L1-L18)
- [NanoKV_cfg.h:1-88](file://NanoKV_cfg.h#L1-L88)
- [NanoKV_port.c:1-95](file://NanoKV_port.c#L1-L95)
- [NanoLog.h:21-28](file://NanoLog.h#L21-L28)
- [NanoLog.c:1-18](file://NanoLog.c#L1-L18)
- [test_nanokv.c:8-12](file://test/test_nanokv.c#L8-L12)
- [NanoKV_test.c:7-13](file://NanoKV_test.c#L7-L13)

## 性能考量
- 增量GC
  - 迁移成本：每次写入迁移固定条目数，避免一次性全量GC
  - 空间利用率：通过阈值触发，平衡写放大与空间浪费
- 缓存
  - LFU替换：对热点键提升命中率
  - 命中率统计：用于评估缓存效果与容量是否合适
- 初始化与扫描
  - nkv_scan()会遍历扇区并修复状态，首次启动或格式化后会有一定开销
- 可靠性
  - 写入采用两阶段提交（WRITING→VALID），并配合CRC校验与掉电恢复

章节来源
- [NanoKV_cfg.h:21-28](file://NanoKV_cfg.h#L21-L28)
- [NanoKV.c:858-900](file://NanoKV.c#L858-L900)
- [NanoKV.c:940-954](file://NanoKV.c#L940-L954)

## 故障排查指南
- GC相关
  - nkv_gc_active()持续为1：检查是否触发条件满足、目标扇区是否有空间、写入是否失败
  - nkv_gc_step()返回0：表示GC已停止（可能因空间不足或写入失败）
  - 增量GC序号回绕：内部使用带符号差值比较，避免溢出导致的错误判断
- 缓存相关
  - 命中率异常低：检查键分布、缓存容量、是否频繁格式化
  - nkv_cache_clear()后仍出现旧数据：确认读取路径是否直接从Flash读取
- 扇区与状态
  - nkv_is_sector_valid(idx)为0：确认该扇区是否被格式化或擦除
  - nkv_get_instance()返回的active_sector/sector_seq异常：检查初始化流程与扫描逻辑

章节来源
- [NanoKV.c:1083-1103](file://NanoKV.c#L1083-L1103)
- [NanoKV.c:1105-1120](file://NanoKV.c#L1105-L1120)
- [NanoKV.c:301-308](file://NanoKV.c#L301-L308)
- [NanoKV.c:1226-1230](file://NanoKV.c#L1226-L1230)

## 结论
- 增量GC与缓存是NanoKV在嵌入式环境中的两大性能抓手：前者摊薄GC开销，后者提升热点读取效率
- nkv_gc_step与nkv_gc_active提供了可控的GC推进机制；nkv_cache_stats与nkv_cache_clear提供了可观测与可干预的缓存管理手段
- nkv_get_instance与nkv_is_sector_valid为调试与诊断提供了便利
- 结合配置参数与测试用例，可在不同硬件与工作负载下获得稳定、可预测的性能表现

## 附录

### 高级功能使用模式与示例（路径指引）
- 增量GC手动推进
  - 在空闲时段循环调用nkv_gc_step(N)，直至nkv_gc_active()返回0
  - 参考：[NanoKV.c:1083-1103](file://NanoKV.c#L1083-L1103)
- 查询GC状态
  - 通过nkv_gc_active()判断是否需要继续推进
  - 参考：[NanoKV.c:1099-1102](file://NanoKV.c#L1099-L1102)
- 缓存统计与清空
  - 使用nkv_cache_stats()获取命中/未命中与命中率
  - 使用nkv_cache_clear()清空缓存与统计
  - 参考：[NanoKV.c:1105-1120](file://NanoKV.c#L1105-L1120)
- 内部状态访问
  - 通过nkv_get_instance()获取全局实例，读取active_sector、sector_seq、write_offset等
  - 通过nkv_is_sector_valid(idx)检查扇区有效性
  - 参考：[NanoKV.c:1226-1230](file://NanoKV.c#L1226-L1230), [NanoKV.c:301-308](file://NanoKV.c#L301-L308)
- 性能监控与调试
  - 使用测试用例中的计时宏与统计结构，对比不同配置下的SET/GET/DEL/GC耗时
  - 参考：[NanoKV_test.c:83-104](file://NanoKV_test.c#L83-L104), [NanoKV_test.c:241-265](file://NanoKV_test.c#L241-L265)
- 故障排查
  - 增量GC失败：检查写入/擦除回调、目标扇区空间、写入失败注入点
  - 缓存异常：确认nkv_cache_clear()调用时机、键长度与值长度限制
  - 参考：[NanoKV_test.c:1347-1407](file://NanoKV_test.c#L1347-L1407), [test_nanokv.c:762-800](file://test/test_nanokv.c#L762-L800)