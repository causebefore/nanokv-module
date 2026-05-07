# NanoKV键值存储模块

<cite>
**本文档引用的文件**
- [NanoKV.h](file://NanoKV.h)
- [NanoKV.c](file://NanoKV.c)
- [NanoKV_cfg.h](file://NanoKV_cfg.h)
- [NanoKV_port.h](file://NanoKV_port.h)
- [NanoKV_port.c](file://NanoKV_port.c)
- [NanoLog.h](file://NanoLog.h)
- [NanoLog.c](file://NanoLog.c)
- [README.md](file://README.md)
- [test_nanokv.c](file://test/test_nanokv.c)
- [NanoKV_test.c](file://NanoKV_test.c)
</cite>

## 目录
1. [简介](#简介)
2. [项目结构](#项目结构)
3. [核心组件](#核心组件)
4. [架构概览](#架构概览)
5. [详细组件分析](#详细组件分析)
6. [依赖关系分析](#依赖关系分析)
7. [性能考虑](#性能考虑)
8. [故障排查指南](#故障排查指南)
9. [结论](#结论)
10. [附录](#附录)

## 简介
NanoKV是一个专为嵌入式系统设计的超轻量级、高性能键值（Key-Value）存储库。该模块采用纯C（C11）实现，具备零动态内存分配、最小内存占用、高效读写性能和卓越可靠性。主要特性包括：
- 追加写入：无需擦除即可更新，减少Flash磨损
- 多扇区环形：自动磨损均衡，充分利用存储空间
- 掉电安全：状态机 + CRC校验保障数据完整性
- LFU缓存：加速热点数据访问，提升读取性能
- 增量垃圾回收：分摊垃圾回收开销，适合实时系统
- 默认值支持：配置项可回退到预设值

## 项目结构
该项目采用模块化设计，主要包含以下核心文件：

```mermaid
graph TB
subgraph "核心模块"
KV[NanoKV.h/c<br/>键值存储核心]
CFG[NanoKV_cfg.h<br/>配置管理]
PORT[NanoKV_port.h/c<br/>移植层接口]
end
subgraph "配套模块"
LOG[NanoLog.h/c<br/>环形日志存储]
end
subgraph "测试模块"
T1[test_nanokv.c<br/>Unity单元测试]
T2[NanoKV_test.c<br/>功能测试套件]
end
subgraph "文档"
DOC[README.md<br/>项目说明]
end
KV --> CFG
KV --> PORT
LOG --> KV
T1 --> KV
T2 --> KV
DOC --> KV
```

**图表来源**
- [NanoKV.h:1-195](file://NanoKV.h#L1-L195)
- [NanoKV.c:1-1232](file://NanoKV.c#L1-L1232)
- [NanoKV_cfg.h:1-88](file://NanoKV_cfg.h#L1-L88)
- [NanoKV_port.h:1-27](file://NanoKV_port.h#L1-L27)
- [NanoKV_port.c:1-95](file://NanoKV_port.c#L1-L95)
- [NanoLog.h:1-137](file://NanoLog.h#L1-L137)
- [NanoLog.c:1-576](file://NanoLog.c#L1-L576)

**章节来源**
- [README.md:1-125](file://README.md#L1-L125)

## 核心组件
NanoKV模块的核心组件包括：

### 1. 数据结构与常量
- **状态常量**：定义了条目的不同状态（已擦除、写入中、有效、预删除、已删除）
- **头部结构**：包含魔数、序列号等扇区头部信息
- **条目头**：包含状态、键长、值长、键哈希等KV条目头部信息
- **默认值结构**：支持配置项的默认值回退机制

### 2. Flash操作接口
- **读写擦除回调**：通过函数指针抽象Flash底层操作
- **Flash配置结构**：封装Flash的基本属性（基地址、扇区大小、扇区数量、对齐要求）

### 3. 缓存系统
- **LFU缓存**：基于最少使用频率算法的缓存机制
- **缓存统计**：提供命中率、命中次数、缺失次数等统计信息

### 4. 增量垃圾回收
- **分步执行**：将GC过程分解为多个小步骤，避免长时间阻塞
- **智能触发**：基于使用率阈值自动触发GC
- **源扇区选择**：选择最旧的扇区作为GC源

**章节来源**
- [NanoKV.h:34-195](file://NanoKV.h#L34-L195)
- [NanoKV.c:19-40](file://NanoKV.c#L19-L40)

## 架构概览
NanoKV采用分层架构设计，从上到下分为应用层、API层、存储管理层、Flash抽象层：

```mermaid
graph TB
subgraph "应用层"
APP[应用程序]
end
subgraph "API层"
API[NanoKV API<br/>nkv_set/get/del/exists<br/>默认值API]
end
subgraph "存储管理层"
SM[存储管理<br/>扇区管理/索引/条目管理]
GC[垃圾回收<br/>全量/增量GC]
CACHE[缓存管理<br/>LFU缓存]
end
subgraph "Flash抽象层"
FA[Flash抽象<br/>nkv_flash_ops_t]
end
subgraph "物理存储"
FS[Flash存储<br/>扇区/条目结构]
end
APP --> API
API --> SM
API --> CACHE
API --> GC
SM --> FA
GC --> FA
CACHE --> FA
FA --> FS
```

**图表来源**
- [NanoKV.h:147-195](file://NanoKV.h#L147-L195)
- [NanoKV.c:835-1232](file://NanoKV.c#L835-L1232)

## 详细组件分析

### LFU缓存机制
LFU（Least Frequently Used）缓存通过访问计数实现热点数据加速访问：

```mermaid
classDiagram
class nkv_cache_entry_t {
+char key[]
+uint8_t value[]
+uint8_t key_len
+uint8_t val_len
+uint8_t valid
+uint32_t access_count
}
class nkv_cache_t {
+nkv_cache_entry_t entries[NKV_CACHE_SIZE]
+uint32_t hit_count
+uint32_t miss_count
}
class nkv_cache_stats_t {
+uint32_t hit_count
+uint32_t miss_count
+float hit_rate
}
nkv_cache_t --> nkv_cache_entry_t : "包含"
nkv_cache_stats_t --> nkv_cache_t : "统计"
```

**图表来源**
- [NanoKV.h:99-124](file://NanoKV.h#L99-L124)

缓存工作流程：
1. **查找缓存**：通过键名查找缓存条目
2. **访问计数**：命中时增加访问计数
3. **LFU替换**：当缓存满时，替换访问计数最小的条目
4. **更新缓存**：新写入的数据更新到缓存中

**章节来源**
- [NanoKV.c:183-265](file://NanoKV.c#L183-L265)

### 增量垃圾回收（GC）
增量GC通过分步执行避免长时间阻塞：

```mermaid
sequenceDiagram
participant APP as 应用程序
participant API as KV API
participant GC as 增量GC
participant SM as 存储管理
participant FA as Flash抽象
APP->>API : nkv_set(key, value)
API->>SM : storage_ensure_space()
SM->>GC : do_incremental_gc()
GC->>GC : start_incremental_gc()
loop 每次写入后
GC->>GC : incremental_gc_step()
GC->>FA : migrate_entry()
FA->>FA : 读取源条目
FA->>FA : 写入目标扇区
FA->>FA : 更新状态为VALID
end
GC->>GC : 擦除源扇区
GC-->>API : 完成
API-->>APP : 返回成功
```

**图表来源**
- [NanoKV.c:621-778](file://NanoKV.c#L621-L778)

增量GC的关键特性：
- **智能触发**：当空闲扇区少于阈值时自动触发
- **源扇区选择**：选择序号最小的扇区作为GC源
- **分步执行**：每次写入后迁移固定数量的条目
- **错误处理**：迁移失败时安全中止

**章节来源**
- [NanoKV.c:621-778](file://NanoKV.c#L621-L778)

### 磨损均衡机制
通过多扇区环形管理和扇区轮转实现自动磨损均衡：

```mermaid
flowchart TD
Start([系统启动]) --> InitScan["扫描所有扇区<br/>确定活动扇区"]
InitScan --> ActiveSector{"是否有空闲扇区?"}
ActiveSector --> |是| UseActive["使用活动扇区写入"]
ActiveSector --> |否| Compact["执行全量GC<br/>迁移有效数据"]
Compact --> SelectTarget["选择目标扇区<br/>优先非相邻扇区"]
SelectTarget --> Migrate["迁移有效数据"]
Migrate --> EraseSource["擦除源扇区"]
EraseSource --> SwitchSector["切换到新扇区"]
UseActive --> CheckSpace{"空间是否充足?"}
CheckSpace --> |是| WriteData["写入数据"]
CheckSpace --> |否| Compact
SwitchSector --> UseActive
WriteData --> End([完成])
```

**图表来源**
- [NanoKV.c:486-619](file://NanoKV.c#L486-L619)

**章节来源**
- [NanoKV.c:486-619](file://NanoKV.c#L486-L619)

### 默认值支持系统
默认值系统提供配置项的自动回退机制：

```mermaid
classDiagram
class nkv_default_t {
+const char* key
+const void* value
+uint8_t len
}
class nkv_instance_t {
+const nkv_default_t* defaults
+uint16_t default_count
+nkv_cache_t cache
}
class nkv_default_api {
+nkv_set_defaults()
+nkv_get_default()
+nkv_find_default()
+nkv_reset_key()
+nkv_reset_all()
}
nkv_instance_t --> nkv_default_t : "包含"
nkv_default_api --> nkv_instance_t : "管理"
```

**图表来源**
- [NanoKV.h:74-80](file://NanoKV.h#L74-L80)
- [NanoKV.h:126-145](file://NanoKV.h#L126-L145)

默认值工作流程：
1. **版本同步**：启动时检查配置版本，自动同步新增的默认值
2. **优先级**：Flash中的值优先于默认值
3. **回退机制**：当键不存在时返回默认值
4. **重置功能**：支持单个键或全部键的重置

**章节来源**
- [NanoKV.c:1124-1226](file://NanoKV.c#L1124-L1226)

### 移植层接口设计
移植层通过Flash抽象接口适配不同硬件平台：

```mermaid
classDiagram
class nkv_flash_ops_t {
+nkv_read_fn read
+nkv_write_fn write
+nkv_erase_fn erase
+uint32_t base
+uint32_t sector_size
+uint8_t sector_count
+uint8_t align
}
class FlashDriver {
+read(addr, buf, len)
+write(addr, buf, len)
+erase(addr)
}
class PortLayer {
+nkv_init()
+nkv_task()
+build_flash_ops()
}
nkv_flash_ops_t --> FlashDriver : "封装"
PortLayer --> nkv_flash_ops_t : "创建"
PortLayer --> FlashDriver : "实现"
```

**图表来源**
- [NanoKV.h:87-97](file://NanoKV.h#L87-L97)
- [NanoKV_port.h:18-21](file://NanoKV_port.h#L18-L21)

移植层实现要点：
- **抽象接口**：通过函数指针抽象Flash操作
- **参数验证**：严格的参数检查和边界验证
- **对齐要求**：确保Flash操作的原子性
- **错误处理**：完善的错误码和日志输出

**章节来源**
- [NanoKV_port.c:12-95](file://NanoKV_port.c#L12-L95)

## 依赖关系分析

```mermaid
graph TB
subgraph "外部依赖"
STD[C标准库<br/>string.h/stdint.h]
UNITY[Unity测试框架<br/>test_nanokv.c]
end
subgraph "内部模块"
KV[NanoKV核心]
PORT[NanoKV移植层]
LOG[NanoLog日志]
TEST[NanoKV测试]
end
subgraph "配置依赖"
CFG[NanoKV_cfg.h]
PORTCFG[NanoKV_port.c]
end
STD --> KV
STD --> LOG
UNITY --> TEST
KV --> CFG
PORT --> PORTCFG
TEST --> KV
TEST --> PORT
LOG --> KV
```

**图表来源**
- [NanoKV.h:21-23](file://NanoKV.h#L21-L23)
- [NanoKV_test.c:7-14](file://NanoKV_test.c#L7-L14)

**章节来源**
- [NanoKV.h:19-23](file://NanoKV.h#L19-L23)
- [NanoKV_test.c:7-14](file://NanoKV_test.c#L7-L14)

## 性能考虑

### 1. 缓存优化
- **LFU算法**：基于访问频率的缓存替换策略
- **配置调优**：通过NKV_CACHE_SIZE调整缓存大小
- **统计监控**：提供命中率统计帮助性能分析

### 2. GC性能优化
- **增量执行**：避免长时间阻塞
- **智能触发**：基于使用率阈值触发
- **源扇区选择**：优先选择最旧扇区

### 3. 存储优化
- **对齐机制**：确保Flash操作的原子性
- **空间管理**：高效的扇区和条目管理
- **CRC校验**：平衡性能和可靠性

### 4. 内存优化
- **零动态分配**：所有内存静态分配
- **紧凑数据结构**：最小化内存占用
- **批量操作**：减少函数调用开销

## 故障排查指南

### 常见问题诊断

#### 1. 初始化失败
**症状**：nkv_internal_init返回NKV_ERR_INVALID
**原因**：
- Flash操作函数指针为空
- 扇区数量小于2或大于最大值
- 对齐参数不符合要求

**解决方案**：
- 检查Flash驱动实现
- 验证配置参数设置
- 确认硬件兼容性

#### 2. 写入失败
**症状**：nkv_set返回NKV_ERR_FLASH或NKV_ERR_NO_SPACE
**原因**：
- Flash写入失败
- 空间不足
- 对齐问题

**解决方案**：
- 检查Flash硬件状态
- 触发GC释放空间
- 验证对齐设置

#### 3. 数据不一致
**症状**：读取到错误数据或崩溃
**原因**：
- 掉电安全机制失效
- Flash 1→0语义不正确
- 缓存一致性问题

**解决方案**：
- 验证掉电安全实现
- 检查Flash驱动的1→0语义
- 清空缓存后重试

### 调试工具
- **日志系统**：NKV_LOG_I/NKV_LOG_E提供详细日志
- **统计信息**：缓存命中率、使用率等指标
- **测试套件**：完整的单元测试和集成测试

**章节来源**
- [NanoKV_cfg.h:33-85](file://NanoKV_cfg.h#L33-L85)
- [test_nanokv.c:130-214](file://test_nanokv.c#L130-L214)

## 结论
NanoKV键值存储模块通过精心设计的架构实现了高性能、高可靠性的嵌入式存储解决方案。其核心优势包括：

1. **卓越的可靠性**：通过状态机和CRC校验确保数据完整性
2. **优秀的性能**：LFU缓存和增量GC提供高效的读写性能
3. **灵活的配置**：丰富的编译时和运行时配置选项
4. **良好的移植性**：清晰的抽象接口适配多种硬件平台

该模块特别适合资源受限的嵌入式环境，为物联网设备、工业控制系统等应用场景提供了可靠的存储解决方案。

## 附录

### API参考

#### 基础操作API
- `nkv_set(key, value, len)` - 设置键值对
- `nkv_get(key, buf, size, out_len)` - 获取键值
- `nkv_del(key)` - 删除键
- `nkv_exists(key)` - 检查键是否存在
- `nkv_get_usage(used, total)` - 获取使用情况

#### 默认值API
- `nkv_set_defaults(defs, count)` - 设置默认值表
- `nkv_get_default(key, buf, size, out_len)` - 获取默认值
- `nkv_find_default(key)` - 查找默认值
- `nkv_reset_key(key)` - 重置单个键
- `nkv_reset_all()` - 重置所有键

#### 缓存API
- `nkv_cache_stats(stats)` - 获取缓存统计
- `nkv_cache_clear()` - 清空缓存

#### 増量GC API
- `nkv_gc_step(steps)` - 执行GC步骤
- `nkv_gc_active()` - 获取GC状态

### 配置选项
- `NKV_CACHE_ENABLE` - 启用缓存（0/1）
- `NKV_INCREMENTAL_GC` - 启用增量GC（0/1）
- `NKV_CACHE_SIZE` - 缓存条目数量
- `NKV_GC_ENTRIES_PER_WRITE` - 每次写入迁移条目数
- `NKV_GC_THRESHOLD_PERCENT` - GC触发阈值百分比

### 移植指南
1. 实现Flash驱动函数（read/write/erase）
2. 配置Flash参数（基地址、扇区大小、扇区数量、对齐）
3. 调整编译配置满足硬件要求
4. 进行充分的测试验证