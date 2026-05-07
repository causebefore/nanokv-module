# 使用情况查询API

<cite>
**本文引用的文件**
- [NanoKV.h](file://NanoKV.h)
- [NanoKV.c](file://NanoKV.c)
- [NanoKV_cfg.h](file://NanoKV_cfg.h)
- [NanoKV_port.c](file://NanoKV_port.c)
- [NanoKV_test.c](file://NanoKV_test.c)
</cite>

## 目录
1. [简介](#简介)
2. [项目结构](#项目结构)
3. [核心组件](#核心组件)
4. [架构概览](#架构概览)
5. [详细组件分析](#详细组件分析)
6. [依赖关系分析](#依赖关系分析)
7. [性能考量](#性能考量)
8. [故障排查指南](#故障排查指南)
9. [结论](#结论)
10. [附录](#附录)

## 简介
本文围绕 NanoKV 的使用情况查询 API nkv_get_usage，系统阐述其存储空间统计机制、已用空间计算、总容量获取与精度说明；并结合仓库中的测试与移植示例，给出调用频率建议、性能开销评估、监控与告警实践、容量规划方法，以及在垃圾回收调度、系统维护与故障诊断中的作用。

## 项目结构
- NanoKV 作为嵌入式键值存储，提供 KV 基础操作、增量 GC、LFU 缓存、掉电安全等能力。
- 使用情况查询 API 位于公共头文件中，实现位于核心实现文件中。
- 配置文件控制键值长度、缓存、GC 策略、阈值等。
- 移植层负责 Flash 读写擦除回调与初始化。
- 测试文件包含使用情况打印、性能统计与 GC 行为验证。

```mermaid
graph TB
subgraph "应用层"
APP["应用代码"]
end
subgraph "NanoKV库"
API["nkv_get_usage<br/>nkv_set/nkv_get/nkv_del"]
CFG["配置: NanoKV_cfg.h"]
PORT["移植: NanoKV_port.c"]
end
subgraph "Flash物理层"
OPS["Flash操作回调<br/>read/write/erase"]
end
APP --> API
API --> PORT
PORT --> OPS
CFG -. 影响行为 .-> API
```

图表来源
- [NanoKV.h](file://NanoKV.h)
- [NanoKV.c](file://NanoKV.c)
- [NanoKV_cfg.h](file://NanoKV_cfg.h)
- [NanoKV_port.c](file://NanoKV_port.c)

章节来源
- [NanoKV.h:149-160](file://NanoKV.h#L149-L160)
- [NanoKV.c:1075-1081](file://NanoKV.c#L1075-L1081)
- [NanoKV_cfg.h:10-32](file://NanoKV_cfg.h#L10-L32)
- [NanoKV_port.c:54-88](file://NanoKV_port.c#L54-L88)

## 核心组件
- nkv_get_usage：返回已用空间与总容量，用于监控与告警。
- 写入偏移 write_offset：表示当前活动扇区的写入位置，是“已用空间”的直接来源。
- 扇区配置：扇区大小与数量决定“总容量”。

章节来源
- [NanoKV.h:159](file://NanoKV.h#L159)
- [NanoKV.c:1075-1081](file://NanoKV.c#L1075-L1081)
- [NanoKV_cfg.h:10-32](file://NanoKV_cfg.h#L10-L32)

## 架构概览
nkv_get_usage 的实现非常简洁：直接读取实例中的 write_offset 作为已用空间，乘以扇区数量与扇区大小作为总容量。这使得统计为 O(1) 操作，不涉及扫描或遍历。

```mermaid
sequenceDiagram
participant Caller as "调用方"
participant API as "nkv_get_usage"
participant Inst as "全局实例 g_nkv"
participant Flash as "Flash配置"
Caller->>API : 调用 nkv_get_usage(&used, &total)
API->>Inst : 读取 write_offset
API->>Flash : 读取 sector_size / sector_count
API-->>Caller : 返回 used=write_offset<br/>total=sector_size*sector_count
```

图表来源
- [NanoKV.c:1075-1081](file://NanoKV.c#L1075-L1081)
- [NanoKV.h:127-145](file://NanoKV.h#L127-L145)
- [NanoKV_cfg.h:10-32](file://NanoKV_cfg.h#L10-L32)

## 详细组件分析

### nkv_get_usage 的实现与语义
- 已用空间 used：来自实例 active_sector 的 write_offset。该偏移在每次成功写入并标记为有效后递增，因此它代表“当前活动扇区上已写入的有效字节数”。
- 总容量 total：来自配置的扇区大小与扇区数量相乘。注意：这是逻辑总容量，实际可用容量可能受对齐、头部、CRC 等影响，但统计口径以“总容量=扇区大小×扇区数量”为准。
- 返回值：若传入指针有效则填充；否则忽略对应输出。

章节来源
- [NanoKV.c:1075-1081](file://NanoKV.c#L1075-L1081)
- [NanoKV.h:127-145](file://NanoKV.h#L127-L145)
- [NanoKV_cfg.h:10-32](file://NanoKV_cfg.h#L10-L32)

### 存储空间统计机制与精度说明
- 统计口径
  - 已用空间：当前活动扇区的写入偏移（字节）。该值在写入成功且状态切换为有效后更新，反映“已写入并有效”的数据量。
  - 总容量：扇区大小 × 扇区数量（字节）。该值来自配置，不考虑擦除粒度、对齐、头部与 CRC 占用。
- 精度与边界
  - 由于统计仅依赖 write_offset，不会扫描历史扇区，因此：
    - 已用空间不包含已被 GC 迁移走的历史有效数据（这些数据在其他扇区有效，但当前扇区的偏移不回退）。
    - 已用空间不包含已删除或预删除条目所占的空间（这些条目在当前扇区可能仍占用空间，但状态为非有效，统计上不计入“有效已用”）。
  - 因此，已用空间是一个“当前活动扇区有效写入累计”的近似值，而非“所有扇区有效数据的精确总和”。在增量 GC 场景下，这种统计更贴近“当前可用空间压力”的直观感受。

章节来源
- [NanoKV.c:1075-1081](file://NanoKV.c#L1075-L1081)
- [NanoKV.c:786-800](file://NanoKV.c#L786-L800)

### 与增量 GC 的关系
- 增量 GC 会在写入过程中触发，将有效数据从旧扇区迁移到新扇区，同时擦除旧扇区。nkv_get_usage 的已用空间统计基于当前活动扇区的 write_offset，因此：
  - 在 GC 过程中，已用空间可能保持稳定或小幅波动，取决于迁移进度与新写入。
  - GC 结束后，旧扇区被擦除，total 保持不变，但“有效数据分布”转移到新扇区，统计口径仍以当前活动扇区为准。

章节来源
- [NanoKV.c:680-775](file://NanoKV.c#L680-L775)
- [NanoKV.c:1075-1081](file://NanoKV.c#L1075-L1081)

### 监控与告警实践
- 基本用法
  - 调用 nkv_get_usage(&used, &total) 获取已用与总容量。
  - 计算使用率：used × 100 / total。
- 告警阈值
  - 可参考配置中的 GC 触发阈值（如 60%-80%），在接近阈值时提前预警。
  - 建议设置多级阈值：如 60%、80%、90%，分别触发不同级别的运维动作。
- 调用频率
  - 建议周期性采样（如每分钟一次），并在关键事件后（如写入、GC 结束）额外采样。
  - 避免在高频写入路径中频繁调用，以免影响吞吐。

章节来源
- [NanoKV_test.c:231-239](file://NanoKV_test.c#L231-L239)
- [NanoKV_cfg.h:22-24](file://NanoKV_cfg.h#L22-L24)

### 容量规划
- 估算可用容量
  - 以 total 为上限，结合业务峰值写入速率与 GC 行为，预留安全余量。
- 扇区规划
  - 根据业务数据量与生命周期，合理设置 sector_count 与 sector_size，平衡碎片与迁移成本。
- 对齐与头部开销
  - 配置中的对齐参数会影响有效写入的对齐粒度，间接影响可用空间利用率。

章节来源
- [NanoKV_cfg.h:10-32](file://NanoKV_cfg.h#L10-L32)
- [NanoKV_port.c:12-51](file://NanoKV_port.c#L12-L51)

### 在垃圾回收调度、系统维护与故障诊断中的作用
- 垃圾回收调度
  - nkv_get_usage 可作为 GC 触发的参考指标之一（结合配置阈值），帮助判断何时启动或暂停 GC。
- 系统维护
  - 定期记录使用率趋势，识别异常增长或下降，辅助容量扩容与健康检查。
- 故障诊断
  - 若发现使用率异常升高且 GC 未及时触发，可通过 nkv_get_usage 与 GC 状态（nkv_gc_active）联合定位问题。

章节来源
- [NanoKV.c:1083-1103](file://NanoKV.c#L1083-L1103)
- [NanoKV_test.c:476-543](file://NanoKV_test.c#L476-L543)

## 依赖关系分析
- nkv_get_usage 依赖全局实例 g_nkv 的 write_offset 与 Flash 配置（sector_size、sector_count）。
- 移植层提供 Flash 操作回调，初始化时填充实例的 flash 字段，从而影响 nkv_get_usage 的 total 计算。

```mermaid
graph LR
Hdr["NanoKV.h<br/>声明API"] --> Impl["NanoKV.c<br/>实现API"]
Cfg["NanoKV_cfg.h<br/>配置参数"] --> Impl
Port["NanoKV_port.c<br/>初始化/Flash回调"] --> Impl
Impl --> Stats["统计: used/total"]
```

图表来源
- [NanoKV.h:149-160](file://NanoKV.h#L149-L160)
- [NanoKV.c:1075-1081](file://NanoKV.c#L1075-L1081)
- [NanoKV_cfg.h:10-32](file://NanoKV_cfg.h#L10-L32)
- [NanoKV_port.c:54-88](file://NanoKV_port.c#L54-L88)

章节来源
- [NanoKV.h:149-160](file://NanoKV.h#L149-L160)
- [NanoKV.c:1075-1081](file://NanoKV.c#L1075-L1081)
- [NanoKV_cfg.h:10-32](file://NanoKV_cfg.h#L10-L32)
- [NanoKV_port.c:54-88](file://NanoKV_port.c#L54-L88)

## 性能考量
- 时间复杂度：O(1)。nkv_get_usage 不进行磁盘扫描或遍历，直接读取内存中的偏移与配置。
- 空间复杂度：O(1)。仅读取少量实例字段。
- 调用频率建议
  - 周期性采样（如每分钟），并在写入、GC 结束等关键节点额外采样。
  - 避免在高频写入路径中频繁调用，以免影响吞吐。
- 与其他统计的配合
  - 可结合缓存命中率（nkv_cache_stats）、GC 次数与耗时（测试中统计）综合评估系统健康度。

章节来源
- [NanoKV_test.c:241-265](file://NanoKV_test.c#L241-L265)
- [NanoKV.c:1105-1114](file://NanoKV.c#L1105-L1114)

## 故障排查指南
- 使用率异常升高
  - 检查是否频繁覆盖写入导致大量无效条目堆积，必要时降低写入频率或优化键设计。
  - 关注 GC 是否处于活跃状态（nkv_gc_active），若未触发，考虑调整阈值或手动干预。
- 数据完整性与一致性
  - nkv_get_usage 仅统计有效写入，不包含无效/删除条目；若怀疑数据缺失，结合 nkv_get 与 nkv_exists 验证。
- 掉电与 GC 安全
  - 测试文件展示了在写入与 GC 过程中注入故障后的数据完整性验证流程，可参考其思路进行回归测试。

章节来源
- [NanoKV_test.c:998-1080](file://NanoKV_test.c#L998-L1080)
- [NanoKV_test.c:1200-1214](file://NanoKV_test.c#L1200-L1214)

## 结论
nkv_get_usage 提供了简单、高效、直观的存储使用情况查询能力。其统计口径以“当前活动扇区的有效写入累计”为主，便于监控与告警；结合配置阈值与 GC 行为，可支撑容量规划与系统维护。在实际工程中，建议将其与缓存统计、GC 状态、性能统计等指标协同使用，形成全面的运行态观测体系。

## 附录

### 代码示例路径（不展示具体代码）
- 基本使用与打印
  - [打印使用情况示例:231-239](file://NanoKV_test.c#L231-L239)
- 初始化与使用情况打印
  - [移植层初始化与使用情况打印:75-81](file://NanoKV_port.c#L75-L81)
- 增量 GC 与使用情况联动
  - [增量 GC 详细测试与使用情况打印:476-543](file://NanoKV_test.c#L476-L543)
- 性能统计与使用情况
  - [性能统计汇总与使用情况打印:241-265](file://NanoKV_test.c#L241-L265)