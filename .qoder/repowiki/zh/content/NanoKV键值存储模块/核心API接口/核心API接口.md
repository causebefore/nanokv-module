# 核心API接口

<cite>
**本文档引用的文件**
- [NanoKV.h](file://NanoKV.h)
- [NanoKV.c](file://NanoKV.c)
- [NanoKV_cfg.h](file://NanoKV_cfg.h)
- [NanoKV_port.h](file://NanoKV_port.h)
- [NanoKV_port.c](file://NanoKV_port.c)
- [NanoKV_test.c](file://NanoKV_test.c)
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
NanoKV是一个专为嵌入式系统设计的轻量级KV存储库，具备以下核心特性：
- 追加写入：无需擦除即可更新，减少Flash磨损
- 多扇区环形：自动磨损均衡，充分利用存储空间
- 掉电安全：状态机 + CRC校验保障数据完整性
- LFU缓存：加速热点数据访问，提升读取性能
- 增量GC：分摊垃圾回收开销，适合实时系统
- 默认值支持：配置项可回退到预设值

## 项目结构
该项目采用模块化设计，主要包含以下核心文件：
- NanoKV.h/NanoKV.c：核心KV存储实现
- NanoKV_cfg.h：配置参数定义
- NanoKV_port.h/NanoKV_port.c：移植层接口
- NanoKV_test.c：完整功能测试用例

```mermaid
graph TB
subgraph "应用层"
App[应用程序]
end
subgraph "移植层"
Port[NanoKV_port.c<br/>Flash操作实现]
PortH[NanoKV_port.h<br/>移植接口声明]
end
subgraph "核心库"
Core[NanoKV.c<br/>核心实现]
Header[NanoKV.h<br/>API接口定义]
Config[NanoKV_cfg.h<br/>配置参数]
end
subgraph "存储层"
Flash[Flash设备]
end
App --> Port
Port --> Core
Core --> Header
Core --> Config
Core --> Flash
```

**图表来源**
- [NanoKV.h:1-195](file://NanoKV.h#L1-L195)
- [NanoKV.c:1-1232](file://NanoKV.c#L1-L1232)
- [NanoKV_port.c:1-95](file://NanoKV_port.c#L1-L95)

**章节来源**
- [NanoKV.h:1-195](file://NanoKV.h#L1-L195)
- [NanoKV.c:1-1232](file://NanoKV.c#L1-L1232)
- [NanoKV_port.c:1-95](file://NanoKV_port.c#L1-L95)

## 核心组件
本节详细介绍NanoKV的核心API组件及其职责分工。

### 初始化相关API
初始化相关API负责系统的启动和状态恢复，确保KV存储处于可用状态。

#### nkv_internal_init
- **功能**：内部初始化，验证Flash操作配置的有效性
- **参数**：
  - `ops`: Flash操作回调函数指针数组
    - `read`: 读取函数指针
    - `write`: 写入函数指针  
    - `erase`: 擦除函数指针
    - `base`: Flash基地址
    - `sector_size`: 扇区大小
    - `sector_count`: 扇区数量
    - `align`: 对齐字节数
- **返回值**：初始化结果（NKV_OK表示成功）
- **使用场景**：系统启动时调用，通常由移植层封装

#### nkv_scan
- **功能**：扫描并恢复系统状态，确定活动扇区和写入偏移
- **参数**：无
- **返回值**：扫描结果（NKV_OK表示成功）
- **使用场景**：系统启动后调用，恢复之前的状态

#### nkv_format
- **功能**：格式化存储区，创建新的扇区布局
- **参数**：无
- **返回值**：格式化结果（NKV_OK表示成功）
- **使用场景**：首次启动或需要重置存储时调用

### 基础CRUD操作API
基础CRUD操作API提供标准的键值对操作能力。

#### nkv_set
- **功能**：设置键值对，支持更新操作
- **参数**：
  - `key`: 键名指针（长度限制为NKV_MAX_KEY_LEN-1）
  - `value`: 值数据指针（可为NULL表示删除）
  - `len`: 值长度（最大NKV_MAX_VALUE_LEN）
- **返回值**：操作结果（NKV_OK表示成功）
- **使用场景**：创建或更新键值对

#### nkv_get
- **功能**：获取键对应的值
- **参数**：
  - `key`: 键名指针
  - `buf`: 输出缓冲区指针
  - `size`: 缓冲区大小
  - `out_len`: 实际读取长度（可为NULL）
- **返回值**：获取结果（NKV_OK表示成功）
- **使用场景**：读取键值对的值

#### nkv_del
- **功能**：删除指定键
- **参数**：
  - `key`: 要删除的键名指针
- **返回值**：删除结果（NKV_OK表示成功）
- **使用场景**：删除不需要的键值对

#### nkv_exists
- **功能**：检查键是否存在
- **参数**：
  - `key`: 要检查的键名指针
- **返回值**：存在性（1表示存在，0表示不存在）
- **使用场景**：键存在性验证

### 高级功能API
高级功能API提供额外的存储管理和优化能力。

#### 使用情况查询
- **nkv_get_usage**: 获取存储使用情况
- **参数**：
  - `used`: 已使用空间指针
  - `total`: 总空间指针
- **返回值**：无（通过输出参数返回）

#### 默认值管理
- **nkv_set_defaults**: 设置默认值表
- **nkv_get_default**: 获取默认值
- **nkv_find_default**: 查找默认值定义
- **nkv_reset_key**: 重置单个键到默认值
- **nkv_reset_all**: 重置所有键到默认值

**章节来源**
- [NanoKV.h:147-195](file://NanoKV.h#L147-L195)
- [NanoKV.c:837-1232](file://NanoKV.c#L837-L1232)

## 架构概览
NanoKV采用分层架构设计，确保各层职责清晰分离。

```mermaid
graph TB
subgraph "应用接口层"
API[KV API<br/>nkv_set/nkv_get/nkv_del/nkv_exists]
Defaults[默认值API<br/>nkv_set_defaults/nkv_get_default]
Utils[工具API<br/>nkv_get_usage/nkv_gc_step]
end
subgraph "核心实现层"
Storage[存储管理<br/>扇区切换/GC/空间管理]
Record[记录编解码<br/>KV条目编码/解码]
Cache[缓存层<br/>LFU缓存管理]
end
subgraph "底层接口层"
FlashOps[Flash操作<br/>读/写/擦除]
FlashDev[Flash设备]
end
API --> Storage
API --> Record
API --> Cache
Defaults --> Storage
Utils --> Storage
Storage --> FlashOps
FlashOps --> FlashDev
```

**图表来源**
- [NanoKV.c:15-40](file://NanoKV.c#L15-L40)
- [NanoKV.c:837-1232](file://NanoKV.c#L837-L1232)

### 数据流分析
NanoKV的核心数据流遵循以下路径：

```mermaid
sequenceDiagram
participant App as 应用程序
participant API as KV API
participant Storage as 存储管理
participant Record as 记录编解码
participant Flash as Flash设备
App->>API : nkv_set(key, value, len)
API->>Storage : find_key(key)
Storage-->>API : 返回旧条目信息
API->>Record : nkv_record_encode()
Record-->>API : 返回编码后的条目
API->>Storage : storage_ensure_space()
Storage->>Flash : 写入新条目
API->>Storage : update_entry_state(PRE_DEL)
API->>Storage : storage_append_entry()
API->>Storage : update_entry_state(DELETED)
API-->>App : 返回NKV_OK
```

**图表来源**
- [NanoKV.c:958-1018](file://NanoKV.c#L958-L1018)
- [NanoKV.c:788-833](file://NanoKV.c#L788-L833)

## 详细组件分析

### 初始化流程分析
初始化流程是系统启动的关键步骤，涉及多个验证和恢复过程。

```mermaid
flowchart TD
Start([系统启动]) --> Init["nkv_internal_init<br/>验证Flash配置"]
Init --> Scan["nkv_scan<br/>扫描活动扇区"]
Scan --> Found{"找到有效扇区？"}
Found --> |是| Restore["恢复写入偏移<br/>扫描异常状态"]
Found --> |否| Format["nkv_format<br/>创建新扇区布局"]
Restore --> VersionSync["nkv_sync_version<br/>同步默认值"]
Format --> VersionSync
VersionSync --> Ready([初始化完成])
```

**图表来源**
- [NanoKV.c:837-940](file://NanoKV.c#L837-L940)
- [NanoKV.c:860-902](file://NanoKV.c#L860-L902)

#### 参数验证机制
初始化过程包含严格的参数验证：

```mermaid
classDiagram
class nkv_internal_init {
+验证ops指针有效性
+验证扇区数量范围
+验证对齐值约束
+断言最大条目大小
+设置全局实例
}
class nkv_scan {
+扫描所有扇区
+查找最大序列号扇区
+恢复写入偏移
+清理异常状态
}
class nkv_format {
+擦除所有扇区
+创建新扇区头
+初始化写入偏移
+重置缓存状态
}
nkv_internal_init --> nkv_scan : "调用"
nkv_scan --> nkv_format : "无有效扇区时调用"
```

**图表来源**
- [NanoKV.c:837-940](file://NanoKV.c#L837-L940)

**章节来源**
- [NanoKV.c:837-940](file://NanoKV.c#L837-L940)

### CRUD操作实现分析
CRUD操作实现了标准的键值对管理功能，具有完善的错误处理机制。

#### 写入操作流程
写入操作是最复杂的操作，涉及状态转换和空间管理：

```mermaid
sequenceDiagram
participant Client as 客户端
participant SetAPI as nkv_set
participant Storage as 存储管理
participant Flash as Flash设备
Client->>SetAPI : nkv_set(key, value, len)
SetAPI->>SetAPI : 参数验证
SetAPI->>Storage : find_key(key)
Storage-->>SetAPI : 返回旧条目地址
alt 旧条目存在
SetAPI->>Storage : update_entry_state(PRE_DEL)
Storage->>Flash : 写入PRE_DEL状态
end
SetAPI->>Storage : storage_ensure_space(size)
Storage->>Flash : 写入新条目(WRITING)
SetAPI->>Storage : update_entry_state(VALID)
alt 旧条目存在
SetAPI->>Storage : update_entry_state(DELETED)
Storage->>Flash : 写入DELETED状态
end
SetAPI-->>Client : 返回NKV_OK
```

**图表来源**
- [NanoKV.c:958-1018](file://NanoKV.c#L958-L1018)
- [NanoKV.c:788-833](file://NanoKV.c#L788-L833)

#### 读取操作流程
读取操作相对简单，但包含了缓存优化：

```mermaid
flowchart TD
GetStart([nkv_get调用]) --> CacheCheck{"缓存命中？"}
CacheCheck --> |是| ReturnCache["返回缓存数据"]
CacheCheck --> |否| FindKey["find_key查找键"]
FindKey --> Found{"找到键？"}
Found --> |否| NotFound["返回NKV_ERR_NOT_FOUND"]
Found --> |是| ReadValue["record_read_value读取值"]
ReadValue --> UpdateCache{"需要更新缓存？"}
UpdateCache --> |是| CacheUpdate["cache_update"]
UpdateCache --> |否| ReturnSuccess["返回NKV_OK"]
CacheUpdate --> ReturnSuccess
ReturnCache --> End([结束])
NotFound --> End
ReturnSuccess --> End
```

**图表来源**
- [NanoKV.c:1020-1056](file://NanoKV.c#L1020-L1056)

**章节来源**
- [NanoKV.c:958-1056](file://NanoKV.c#L958-L1056)

### 默认值管理系统
默认值系统提供了配置项的回退机制，确保系统在缺少用户配置时仍能正常运行。

```mermaid
classDiagram
class nkv_default_t {
+const char* key
+const void* value
+uint8_t len
}
class nkv_instance_t {
+defaults : nkv_default_t*
+default_count : uint16_t
+nkv_sync_version()
+nkv_set_defaults()
}
class nkv_sync_version {
+检查版本号
+同步默认值
+更新版本记录
}
nkv_instance_t --> nkv_default_t : "包含"
nkv_sync_version --> nkv_default_t : "使用"
```

**图表来源**
- [NanoKV.h:74-80](file://NanoKV.h#L74-L80)
- [NanoKV.c:1126-1163](file://NanoKV.c#L1126-L1163)

#### 默认值API使用模式
默认值API提供了灵活的配置管理方式：

```mermaid
sequenceDiagram
participant App as 应用程序
participant Defaults as 默认值API
participant KV as KV存储
participant Version as 版本管理
App->>Defaults : nkv_set_defaults(defaults, count)
Defaults->>Version : nkv_sync_version()
Version->>KV : 检查版本记录
alt 版本不匹配
Version->>KV : 写入默认值
Version->>KV : 更新版本号
end
App->>Defaults : nkv_get_default(key, buf, size)
Defaults->>KV : nkv_get(key, ...)
alt 键存在
KV-->>Defaults : 返回值
Defaults-->>App : 返回NKV_OK
else 键不存在
Defaults->>Defaults : 查找默认定义
alt 找到默认值
Defaults-->>App : 返回默认值
else 未找到
Defaults-->>App : 返回NKV_ERR_NOT_FOUND
end
end
```

**图表来源**
- [NanoKV.c:1157-1226](file://NanoKV.c#L1157-L1226)

**章节来源**
- [NanoKV.c:1126-1226](file://NanoKV.c#L1126-L1226)

## 依赖分析
NanoKV的依赖关系清晰明确，各模块间耦合度低，便于维护和扩展。

```mermaid
graph TB
subgraph "外部依赖"
StdLib[C标准库<br/>string.h/stdint.h]
Platform[平台特定<br/>移植层接口]
end
subgraph "核心模块"
Header[NanoKV.h<br/>接口定义]
Impl[NanoKV.c<br/>实现]
Config[NanoKV_cfg.h<br/>配置]
PortH[NanoKV_port.h<br/>移植接口]
PortC[NanoKV_port.c<br/>移植实现]
end
subgraph "测试模块"
Test[NanoKV_test.c<br/>功能测试]
end
StdLib --> Header
StdLib --> Impl
Platform --> PortH
Platform --> PortC
Header --> Impl
Config --> Impl
PortH --> PortC
Impl --> Test
Header --> Test
```

**图表来源**
- [NanoKV.h:19-22](file://NanoKV.h#L19-L22)
- [NanoKV.c:15](file://NanoKV.c#L15)
- [NanoKV_port.c:7-9](file://NanoKV_port.c#L7-L9)

### 关键依赖关系
- **配置依赖**：所有核心功能都依赖配置参数进行编译时优化
- **移植层依赖**：核心实现依赖移植层提供的Flash操作函数
- **测试依赖**：测试模块依赖核心API进行功能验证

**章节来源**
- [NanoKV.h:19-22](file://NanoKV.h#L19-L22)
- [NanoKV.c:15](file://NanoKV.c#L15)
- [NanoKV_port.c:7-9](file://NanoKV_port.c#L7-L9)

## 性能考虑
NanoKV在设计时充分考虑了嵌入式系统的性能要求，采用了多种优化策略。

### 缓存优化
LFU（Least Frequently Used）缓存系统显著提升了热点数据的访问性能：

```mermaid
flowchart TD
Access([数据访问]) --> CacheLookup["查找缓存"]
CacheLookup --> Hit{"缓存命中？"}
Hit --> |是| FastReturn["快速返回缓存数据"]
Hit --> |否| SlowPath["慢路径：Flash读取"]
SlowPath --> UpdateCache["更新缓存"]
UpdateCache --> Evict{"需要替换？"}
Evict --> |是| LFUEvict["LFU算法选择替换项"]
Evict --> |否| StoreData["存储新数据"]
LFUEvict --> StoreData
StoreData --> FastReturn
```

**图表来源**
- [NanoKV.c:183-265](file://NanoKV.c#L183-L265)

### 增量GC优化
增量垃圾回收避免了长时间的系统阻塞：

```mermaid
flowchart TD
Trigger([GC触发条件]) --> CheckFree{"空闲扇区数量"}
CheckFree --> |不足| StartGC["start_incremental_gc"]
StartGC --> Iterate["incremental_gc_step循环"]
Iterate --> Migrate{"需要迁移条目？"}
Migrate --> |是| MigrateEntry["迁移有效条目"]
Migrate --> |否| NextStep["下一个条目"]
MigrateEntry --> NextStep
NextStep --> More{"还有条目？"}
More --> |是| Iterate
More --> |否| EraseSource["擦除源扇区"]
EraseSource --> Complete([GC完成])
```

**图表来源**
- [NanoKV.c:621-778](file://NanoKV.c#L621-L778)

### 写入性能优化
- **追加写入**：避免擦除操作，减少Flash磨损
- **状态机保护**：WRITING→VALID的两阶段提交确保数据一致性
- **批量迁移**：每次写入后迁移固定数量的条目，分摊GC开销

## 故障排查指南
本节提供常见问题的诊断和解决方案。

### 初始化相关问题
1. **nkv_internal_init返回NKV_ERR_INVALID**
   - 检查Flash操作函数指针是否有效
   - 验证扇区数量是否在允许范围内
   - 确认对齐值满足原子写入要求

2. **nkv_scan返回NKV_ERR_FLASH**
   - 检查Flash读取函数实现
   - 验证Flash地址映射正确性
   - 确认Flash设备可用性

### 运行时操作问题
1. **nkv_set返回NKV_ERR_NO_SPACE**
   - 检查存储空间是否充足
   - 观察是否触发了GC但空间仍不足
   - 考虑增加扇区数量或减小值大小

2. **nkv_get返回NKV_ERR_NOT_FOUND**
   - 确认键名拼写正确
   - 检查键是否已被删除
   - 验证默认值设置是否正确

### 性能问题诊断
1. **缓存命中率低**
   - 检查缓存大小配置
   - 分析热点数据分布
   - 考虑调整LFU参数

2. **GC频繁触发**
   - 监控存储使用率
   - 检查数据更新频率
   - 调整GC阈值参数

**章节来源**
- [NanoKV.c:837-1232](file://NanoKV.c#L837-L1232)

## 结论
NanoKV作为一个专业的嵌入式KV存储解决方案，具有以下优势：
- **可靠性高**：双状态机保护和CRC校验确保数据完整性
- **性能优异**：LFU缓存和增量GC优化系统性能
- **易于使用**：简洁的API设计和完善的错误处理
- **可配置性强**：丰富的配置选项适应不同应用场景

通过合理的配置和使用，NanoKV能够为嵌入式系统提供稳定可靠的键值存储服务。

## 附录

### API使用示例
以下示例展示了各种API的典型使用模式：

#### 基础KV操作示例
```c
// 初始化系统
nkv_err_t err = nkv_internal_init(&flash_ops);
if (err != NKV_OK) {
    // 处理初始化错误
}

err = nkv_scan();
if (err != NKV_OK) {
    // 处理扫描错误
}

// 设置键值对
uint32_t volume = 50;
err = nkv_set("volume", &volume, sizeof(volume));
if (err != NKV_OK) {
    // 处理设置错误
}

// 获取键值
uint32_t read_volume;
uint8_t len;
err = nkv_get("volume", &read_volume, sizeof(read_volume), &len);
if (err != NKV_OK) {
    // 处理获取错误
}

// 检查键存在性
if (nkv_exists("volume")) {
    // 键存在
}

// 删除键
err = nkv_del("volume");
```

#### 默认值管理示例
```c
// 定义默认值
static const nkv_default_t defaults[] = {
    {.key = "brightness", .value = &brightness_default, .len = sizeof(uint32_t)},
    {.key = "mode", .value = &mode_default, .len = sizeof(uint8_t)}
};

// 设置默认值
nkv_set_defaults(defaults, sizeof(defaults)/sizeof(defaults[0]));

// 获取默认值
uint32_t brightness;
uint8_t len;
err = nkv_get_default("brightness", &brightness, sizeof(brightness), &len);

// 重置到默认值
err = nkv_reset_key("brightness");
```

#### 性能监控示例
```c
// 获取使用情况
uint32_t used, total;
nkv_get_usage(&used, &total);
printf("使用率: %.1f%%\n", (float)used/total * 100);

// 缓存统计
#if NKV_CACHE_ENABLE
nkv_cache_stats_t stats;
nkv_cache_stats(&stats);
printf("缓存命中率: %.1f%%\n", stats.hit_rate);
#endif
```

### 最佳实践建议
1. **初始化顺序**：始终按照nkv_internal_init→nkv_scan的顺序进行初始化
2. **错误处理**：对所有API调用都要检查返回值
3. **内存管理**：合理设置缓存大小，避免过度占用RAM
4. **GC监控**：定期检查存储使用率，及时调整GC参数
5. **数据备份**：重要配置建议同时维护默认值和用户设置

**章节来源**
- [NanoKV_test.c:269-305](file://NanoKV_test.c#L269-L305)
- [NanoKV_test.c:307-350](file://NanoKV_test.c#L307-L350)
- [NanoKV_test.c:1718-1728](file://NanoKV_test.c#L1718-L1728)