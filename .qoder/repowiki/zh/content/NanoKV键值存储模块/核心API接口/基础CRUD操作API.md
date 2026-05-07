# 基础CRUD操作API

<cite>
**本文档引用的文件**
- [NanoKV.h](file://NanoKV.h)
- [NanoKV.c](file://NanoKV.c)
- [NanoKV_cfg.h](file://NanoKV_cfg.h)
- [NanoKV_port.h](file://NanoKV_port.h)
- [NanoKV_port.c](file://NanoKV_port.c)
- [test_nanokv.c](file://test/test_nanokv.c)
- [NanoKV_test.c](file://NanoKV_test.c)
- [README.md](file://README.md)
</cite>

## 目录
1. [简介](#简介)
2. [项目结构](#项目结构)
3. [核心组件](#核心组件)
4. [架构概览](#架构概览)
5. [详细组件分析](#详细组件分析)
6. [依赖分析](#依赖分析)
7. [性能考虑](#性能考虑)
8. [故障排查指南](#故障排查指南)
9. [结论](#结论)
10. [附录](#附录)

## 简介
本文件面向NanoKV基础CRUD操作API，围绕nkv_set、nkv_get、nkv_del、nkv_exists四个核心函数，系统阐述其参数验证、数据写入/读取机制、状态管理、错误处理策略，并结合测试用例展示典型使用模式与边界条件。文档同时提供性能优化建议与常见问题排查方法，帮助开发者在嵌入式环境中稳定高效地使用KV存储。

## 项目结构
NanoKV模块采用分层设计，核心文件与职责如下：
- NanoKV.h/NanoKV.c：KV存储核心逻辑、状态机、GC、缓存、默认值等
- NanoKV_cfg.h：编译期配置（键值长度、缓存、GC策略、可靠性选项）
- NanoKV_port.h/NanoKV_port.c：移植层，封装Flash读写擦除接口
- test/test_nanokv.c：Unity单元测试，覆盖正常路径、边界值、错误码
- NanoKV_test.c：完整功能测试，包含性能基准、GC正确性、掉电安全等
- README.md：项目概述、快速开始、构建与测试说明

```mermaid
graph TB
subgraph "应用层"
APP["应用代码"]
end
subgraph "接口层"
API["KV API<br/>nkv_set/nkv_get/nkv_del/nkv_exists"]
end
subgraph "核心实现"
CORE["KV核心逻辑<br/>状态机/条目编码/索引"]
GC["垃圾回收<br/>全量/增量"]
CACHE["LFU缓存"]
DEFAULTS["默认值支持"]
end
subgraph "存储抽象"
PORT["移植层接口<br/>Flash操作回调"]
FLASH["物理Flash"]
end
APP --> API
API --> CORE
CORE --> GC
CORE --> CACHE
CORE --> DEFAULTS
CORE --> PORT
PORT --> FLASH
```

图表来源
- [NanoKV.h:147-170](file://NanoKV.h#L147-L170)
- [NanoKV.c:956-1016](file://NanoKV.c#L956-L1016)
- [NanoKV.c:1018-1054](file://NanoKV.c#L1018-L1054)
- [NanoKV.c:1056-1064](file://NanoKV.c#L1056-L1064)
- [NanoKV.c:1066-1073](file://NanoKV.c#L1066-L1073)
- [NanoKV_port.c:54-88](file://NanoKV_port.c#L54-L88)

章节来源
- [README.md:29-36](file://README.md#L29-L36)
- [NanoKV.h:147-170](file://NanoKV.h#L147-L170)

## 核心组件
- KV API接口：nkv_set、nkv_get、nkv_del、nkv_exists，提供键值对的增删改查能力
- 存储层：多扇区环形结构，支持磨损均衡；条目采用两阶段提交（WRITING→VALID）保证掉电安全
- 垃圾回收：全量GC与增量GC两种策略，增量GC将GC开销摊薄到日常写入中
- 缓存层：LFU缓存提升热点数据读取性能
- 默认值：支持配置版本自动同步，默认值回退机制
- 移植层：通过回调函数抽象Flash操作，便于适配不同MCU平台

章节来源
- [NanoKV.h:147-170](file://NanoKV.h#L147-L170)
- [NanoKV.h:172-186](file://NanoKV.h#L172-L186)
- [NanoKV_cfg.h:10-29](file://NanoKV_cfg.h#L10-L29)

## 架构概览
下图展示了KV CRUD操作在各层之间的调用关系与数据流。

```mermaid
sequenceDiagram
participant App as "应用"
participant API as "KV API"
participant Core as "核心逻辑"
participant Port as "移植层"
participant Flash as "Flash存储"
App->>API : 调用nkv_set(key,val,len)
API->>Core : 参数校验/查找旧条目
Core->>Core : 编码新条目(状态=WRITING)
Core->>Core : 确保空间(切换扇区/GC)
Core->>Port : 写入条目
Port->>Flash : Flash写入
Core->>Core : 更新状态为VALID
Core->>Core : 标记旧键为PRE_DEL/DELETED
Core-->>API : 返回结果
API-->>App : 返回NKV_OK/错误码
```

图表来源
- [NanoKV.c:956-1016](file://NanoKV.c#L956-L1016)
- [NanoKV.c:786-801](file://NanoKV.c#L786-L801)
- [NanoKV_port.c:43-51](file://NanoKV_port.c#L43-L51)

## 详细组件分析

### nkv_set 键值设置流程
nkv_set负责新增或更新键值对，核心流程如下：
- 参数验证：检查初始化状态、键指针、值长度上限、值指针与长度一致性
- 查找旧条目：在所有扇区中按哈希加速查找，定位同名键的旧条目
- 条目编码：调用记录编码函数生成包含状态、键长、值长、键哈希、键值与CRC的条目
- 空间确保：若活动扇区空间不足，尝试切换到空闲扇区；否则触发全量GC
- 两阶段提交：先写入新条目（状态=WRITING），再更新状态为VALID；如为更新，旧条目先标记为PRE_DEL，随后再标记为DELETED
- 缓存与GC：更新缓存；如启用增量GC，执行一次增量GC步骤
- 错误处理：任何环节失败均返回相应错误码

```mermaid
flowchart TD
Start(["进入nkv_set"]) --> CheckInit["检查初始化/参数有效性"]
CheckInit --> |非法| ReturnErr["返回NKV_ERR_INVALID"]
CheckInit --> |有效| FindOld["查找旧条目(哈希加速)"]
FindOld --> Encode["编码新条目(状态=WRITING)"]
Encode --> EnsureSpace["确保空间(切换扇区/GC)"]
EnsureSpace --> |空间不足| ReturnNoSpace["返回NKV_ERR_NO_SPACE"]
EnsureSpace --> |空间足够| WriteEntry["写入新条目"]
WriteEntry --> UpdateState["更新状态为VALID"]
UpdateState --> MarkOld["标记旧键为PRE_DEL/DELETED"]
MarkOld --> CacheGC["更新缓存/增量GC"]
CacheGC --> Done(["返回NKV_OK"])
```

图表来源
- [NanoKV.c:956-1016](file://NanoKV.c#L956-L1016)
- [NanoKV.c:786-801](file://NanoKV.c#L786-L801)
- [NanoKV.c:808-831](file://NanoKV.c#L808-L831)

章节来源
- [NanoKV.c:956-1016](file://NanoKV.c#L956-L1016)
- [NanoKV.c:786-801](file://NanoKV.c#L786-L801)
- [NanoKV.c:808-831](file://NanoKV.c#L808-L831)

### nkv_get 数据读取逻辑
nkv_get负责读取键对应的值，流程如下：
- 参数验证：检查初始化状态、键指针、输出缓冲区指针
- 缓存命中：若启用缓存且命中，直接拷贝缓存值并返回
- 查找条目：在所有扇区中按哈希加速查找，定位有效条目
- 值读取：调用记录读取函数，按需进行CRC校验，拷贝值到用户缓冲区
- 缓存更新：若启用缓存且读取长度不超过缓冲区，更新缓存
- 返回处理：返回NKV_OK或错误码（如未找到、CRC错误、Flash读取失败）

```mermaid
sequenceDiagram
participant App as "应用"
participant API as "nkv_get"
participant Cache as "缓存"
participant Core as "核心逻辑"
participant Port as "移植层"
participant Flash as "Flash"
App->>API : nkv_get(key,buf,size,out_len)
API->>Cache : 查找缓存
alt 命中
Cache-->>API : 返回缓存值
API-->>App : 返回NKV_OK
else 未命中
API->>Core : 查找条目(哈希加速)
Core->>Port : 读取条目头/键/值/CRC
Port->>Flash : Flash读取
Core->>Core : CRC校验(可选)
Core-->>API : 返回值/错误码
API-->>App : 返回NKV_OK或错误码
end
```

图表来源
- [NanoKV.c:1018-1054](file://NanoKV.c#L1018-L1054)
- [NanoKV.c:138-166](file://NanoKV.c#L138-L166)

章节来源
- [NanoKV.c:1018-1054](file://NanoKV.c#L1018-L1054)
- [NanoKV.c:138-166](file://NanoKV.c#L138-L166)

### nkv_del 删除操作
nkv_del通过将键对应的值长度设置为0来实现删除，内部调用nkv_set(key, NULL, 0)：
- 缓存清理：删除缓存中对应键
- 调用nkv_set：以值长度为0写入墓碑条目，标记为有效状态
- 返回值：返回nkv_set的执行结果

```mermaid
flowchart TD
Start(["进入nkv_del"]) --> Validate["校验键指针"]
Validate --> |非法| ReturnInvalid["返回NKV_ERR_INVALID"]
Validate --> CacheRemove["从缓存移除键"]
CacheRemove --> CallSet["调用nkv_set(key,NULL,0)"]
CallSet --> Done(["返回结果"])
```

图表来源
- [NanoKV.c:1056-1064](file://NanoKV.c#L1056-L1064)

章节来源
- [NanoKV.c:1056-1064](file://NanoKV.c#L1056-L1064)

### nkv_exists 存在性检查
nkv_exists用于判断键是否存在，内部通过查找条目并检查值长度实现：
- 初始化检查：未初始化或键为空则返回0
- 查找条目：在所有扇区中按哈希加速查找
- 判断条件：若找到条目且值长度大于0，返回1；否则返回0

```mermaid
flowchart TD
Start(["进入nkv_exists"]) --> InitCheck["检查初始化/键指针"]
InitCheck --> |非法| ReturnFalse["返回0"]
InitCheck --> Find["查找条目(哈希加速)"]
Find --> Found{"找到且值长度>0?"}
Found --> |是| ReturnTrue["返回1"]
Found --> |否| ReturnFalse
```

图表来源
- [NanoKV.c:1066-1073](file://NanoKV.c#L1066-L1073)

章节来源
- [NanoKV.c:1066-1073](file://NanoKV.c#L1066-L1073)

## 依赖分析
- 接口依赖：nkv_set/nkv_get/nkv_del/nkv_exists依赖核心逻辑层的条目编码、查找、状态更新、空间管理、GC与缓存
- 存储依赖：核心逻辑通过移植层回调访问Flash，依赖Flash的对齐、擦写语义与容量规划
- 配置依赖：缓存、GC策略、可靠性选项由配置文件控制，影响运行时行为与性能

```mermaid
graph LR
API["KV API"] --> Core["核心逻辑"]
Core --> Port["移植层"]
Port --> Flash["Flash"]
Core --> CFG["配置文件"]
CFG --> Core
```

图表来源
- [NanoKV.h:147-170](file://NanoKV.h#L147-L170)
- [NanoKV_cfg.h:10-29](file://NanoKV_cfg.h#L10-L29)
- [NanoKV_port.c:43-51](file://NanoKV_port.c#L43-L51)

章节来源
- [NanoKV.h:147-170](file://NanoKV.h#L147-L170)
- [NanoKV_cfg.h:10-29](file://NanoKV_cfg.h#L10-L29)
- [NanoKV_port.c:43-51](file://NanoKV_port.c#L43-L51)

## 性能考虑
- 缓存优化：启用LFU缓存可显著降低热点键的读取延迟；合理设置缓存大小与条目数量
- 增量GC：在高写入负载下，增量GC将GC开销摊薄到每次写入，避免长时间阻塞
- 对齐与空间：确保Flash对齐参数满足状态字段原子写需求；预留足够的空闲扇区以减少GC触发
- 值长度：尽量控制值长度在NKV_MAX_VALUE_LEN范围内，避免频繁GC与写放大
- 哈希冲突：键名哈希冲突可能导致额外的精确比较开销，建议选择分布均匀的键命名策略

## 故障排查指南
- 初始化失败：检查移植层Flash回调是否正确实现，对齐参数是否满足要求
- 写入失败：核对空间是否充足，是否存在Flash写入失败；关注WRITING状态的脏数据清理
- 读取失败：确认键是否存在且值长度有效；检查CRC校验是否开启，必要时启用读取时CRC校验
- 删除无效：确认调用nkv_del而非nkv_set；检查缓存是否命中导致的视觉差异
- GC异常：观察GC触发频率与扇区切换；在GC过程中避免并发写入导致的状态不一致

章节来源
- [test_nanokv.c:130-214](file://test/test_nanokv.c#L130-L214)
- [test_nanokv.c:282-398](file://test/test_nanokv.c#L282-L398)
- [test_nanokv.c:417-483](file://test/test_nanokv.c#L417-L483)
- [test_nanokv.c:499-521](file://test/test_nanokv.c#L499-L521)
- [test_nanokv.c:526-554](file://test/test_nanokv.c#L526-L554)

## 结论
NanoKV的基础CRUD API通过严谨的状态机、可靠的Flash抽象与灵活的配置选项，在嵌入式环境中提供了高效稳定的键值存储能力。nkv_set采用两阶段提交与墓碑标记确保数据一致性；nkv_get结合哈希加速与可选CRC校验保障读取正确性；nkv_del通过墓碑机制实现软删除；nkv_exists提供快速存在性判断。配合LFU缓存与增量GC，可在高写入场景下维持良好的性能与可靠性。

## 附录

### 使用模式与最佳实践
- 基础写入/读取/删除
  - 写入：nkv_set(key, &value, sizeof(value))
  - 读取：nkv_get(key, buf, sizeof(buf), &len)
  - 删除：nkv_del(key)
- 错误处理
  - 检查返回值，针对NKV_ERR_NOT_FOUND、NKV_ERR_NO_SPACE、NKV_ERR_INVALID、NKV_ERR_FLASH、NKV_ERR_CRC分别处理
- 边界条件
  - 键长度不超过NKV_MAX_KEY_LEN-1；值长度不超过NKV_MAX_VALUE_LEN
  - 缓冲区大小不足时，读取会被截断，out_len返回实际长度
- 性能优化
  - 启用缓存并合理设置缓存大小
  - 控制值长度，避免过大值导致频繁GC
  - 使用增量GC策略应对高写入负载

章节来源
- [test_nanokv.c:282-398](file://test/test_nanokv.c#L282-L398)
- [test_nanokv.c:417-483](file://test/test_nanokv.c#L417-L483)
- [test_nanokv.c:499-521](file://test/test_nanokv.c#L499-L521)
- [test_nanokv.c:526-554](file://test/test_nanokv.c#L526-L554)