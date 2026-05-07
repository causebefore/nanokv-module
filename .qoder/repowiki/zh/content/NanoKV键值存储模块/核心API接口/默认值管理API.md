# 默认值管理API

<cite>
**本文档引用的文件**
- [NanoKV.h](file://NanoKV.h)
- [NanoKV.c](file://NanoKV.c)
- [NanoKV_cfg.h](file://NanoKV_cfg.h)
- [test_nanokv.c](file://test/test_nanokv.c)
- [NanoKV_port.c](file://NanoKV_port.c)
- [NanoKV_port.h](file://NanoKV_port.h)
- [README.md](file://README.md)
</cite>

## 目录
1. [简介](#简介)
2. [项目结构](#项目结构)
3. [核心组件](#核心组件)
4. [架构概览](#架构概览)
5. [详细组件分析](#详细组件分析)
6. [依赖关系分析](#依赖关系分析)
7. [性能考虑](#性能考虑)
8. [故障排除指南](#故障排除指南)
9. [结论](#结论)
10. [附录](#附录)

## 简介

NanoKV默认值管理API是一套专为嵌入式系统设计的配置管理解决方案，提供了强大的默认值配置、批量设置和生命周期管理功能。该API允许开发者为关键配置项设置预设值，当设备首次运行或配置被重置时，系统能够自动回退到这些预设值，确保设备始终处于正确的初始状态。

默认值管理系统的核心优势包括：
- **配置版本自动同步**：支持固件升级后的默认参数自动更新
- **回退机制**：当Flash中不存在配置时自动使用默认值
- **批量重置**：支持一键重置所有配置到默认状态
- **数据一致性保证**：通过状态机和CRC校验确保数据完整性

## 项目结构

NanoKV项目采用模块化设计，主要包含以下核心文件：

```mermaid
graph TB
subgraph "核心模块"
A[NanoKV.h<br/>公共接口定义]
B[NanoKV.c<br/>核心实现]
C[NanoKV_cfg.h<br/>配置文件]
end
subgraph "移植层"
D[NanoKV_port.h<br/>移植接口]
E[NanoKV_port.c<br/>Flash操作实现]
end
subgraph "测试模块"
F[test_nanokv.c<br/>单元测试]
end
subgraph "日志模块"
G[NanoLog.h/c<br/>日志系统]
end
A --> B
B --> C
D --> E
F --> A
F --> B
```

**图表来源**
- [NanoKV.h:1-195](file://NanoKV.h#L1-L195)
- [NanoKV.c:1-1230](file://NanoKV.c#L1-L1230)
- [NanoKV_cfg.h:1-88](file://NanoKV_cfg.h#L1-L88)

**章节来源**
- [README.md:29-36](file://README.md#L29-L36)

## 核心组件

默认值管理API包含以下核心组件：

### 默认值结构体
```c
typedef struct
{
    const char* key;    // 键名
    const void* value;  // 值指针
    uint8_t     len;    // 值长度
} nkv_default_t;
```

### 主要API函数
- `nkv_set_defaults()`: 设置默认值表
- `nkv_get_default()`: 获取默认值（支持回退）
- `nkv_find_default()`: 查找特定默认值
- `nkv_reset_key()`: 重置单个键到默认值
- `nkv_reset_all()`: 重置所有键到默认值

**章节来源**
- [NanoKV.h:74-166](file://NanoKV.h#L74-L166)
- [NanoKV.c:1155-1224](file://NanoKV.c#L1155-L1224)

## 架构概览

默认值管理系统的整体架构采用分层设计：

```mermaid
graph TB
subgraph "应用层"
A[应用程序]
end
subgraph "默认值管理层"
B[nkv_set_defaults<br/>设置默认值表]
C[nkv_get_default<br/>获取默认值]
D[nkv_find_default<br/>查找默认值]
E[nkv_reset_key<br/>重置单个键]
F[nkv_reset_all<br/>重置所有键]
end
subgraph "存储层"
G[Flash存储]
H[配置版本管理]
end
subgraph "内部同步机制"
I[nkv_sync_version<br/>版本同步]
end
A --> B
A --> C
A --> D
A --> E
A --> F
C --> G
E --> G
F --> G
B --> I
I --> H
I --> G
```

**图表来源**
- [NanoKV.c:1124-1161](file://NanoKV.c#L1124-L1161)
- [NanoKV.c:1178-1224](file://NanoKV.c#L1178-L1224)

## 详细组件分析

### nkv_set_defaults 函数

#### 功能概述
`nkv_set_defaults`函数负责设置默认值表，这是默认值管理系统的核心入口点。

#### 实现细节
```c
void nkv_set_defaults(const nkv_default_t* defs, uint16_t count)
{
    g_nkv.defaults      = defs;
    g_nkv.default_count = count;
    nkv_sync_version();
}
```

#### 生命周期管理
1. **初始化阶段**：设置默认值表指针和计数
2. **版本同步**：立即触发`nkv_sync_version()`进行配置同步
3. **持久化**：通过版本同步机制确保默认值在系统启动时生效

#### 批量设置机制
- 支持一次性设置多个默认值
- 通过数组形式传递，默认值表连续存储
- 提供计数参数控制默认值数量

**章节来源**
- [NanoKV.c:1155-1161](file://NanoKV.c#L1155-L1161)

### nkv_get_default 函数

#### 功能概述
`nkv_get_default`函数实现了智能的默认值获取逻辑，具备回退机制。

#### 获取流程
```mermaid
sequenceDiagram
participant App as 应用程序
participant API as nkv_get_default
participant KV as KV存储
participant Defaults as 默认值表
App->>API : 请求获取键值
API->>KV : 检查Flash中是否存在键
KV-->>API : 返回查找结果
alt 键存在于Flash中
API->>KV : 读取Flash中的值
KV-->>API : 返回Flash值
API-->>App : 返回Flash值
else 键不存在或为空
API->>Defaults : 查找默认值
Defaults-->>API : 返回默认值
API->>App : 返回默认值
end
```

**图表来源**
- [NanoKV.c:1178-1196](file://NanoKV.c#L1178-L1196)

#### 回退机制
1. **优先级检查**：首先尝试从Flash存储中读取
2. **默认值回退**：如果Flash中不存在或为空，使用默认值表
3. **错误处理**：如果两者都不存在，返回`NKV_ERR_NOT_FOUND`

#### 错误处理策略
- 参数验证：检查键名和缓冲区的有效性
- 空值处理：正确处理NULL指针和空字符串
- 类型安全：确保返回值长度不超过请求大小

**章节来源**
- [NanoKV.c:1178-1196](file://NanoKV.c#L1178-L1196)

### nkv_find_default 函数

#### 功能概述
`nkv_find_default`函数提供高效的默认值查找算法。

#### 查找算法
```mermaid
flowchart TD
Start([函数入口]) --> CheckParams["检查参数有效性"]
CheckParams --> ParamsValid{"参数有效?"}
ParamsValid --> |否| ReturnNull["返回NULL"]
ParamsValid --> |是| CheckDefaults["检查默认值表"]
CheckDefaults --> DefaultsExist{"默认值表存在?"}
DefaultsExist --> |否| ReturnNull
DefaultsExist --> |是| CalcKeyLen["计算键长度"]
CalcKeyLen --> LoopDefaults["遍历默认值表"]
LoopDefaults --> CompareLen{"键长度匹配?"}
CompareLen --> |否| NextDefault["检查下一个默认值"]
CompareLen --> |是| CompareKey["比较键内容"]
CompareKey --> KeyMatch{"键完全匹配?"}
KeyMatch --> |是| ReturnDefault["返回默认值指针"]
KeyMatch --> |否| NextDefault
NextDefault --> MoreDefaults{"还有更多默认值?"}
MoreDefaults --> |是| LoopDefaults
MoreDefaults --> |否| ReturnNull
ReturnNull --> End([函数结束])
ReturnDefault --> End
```

**图表来源**
- [NanoKV.c:1163-1176](file://NanoKV.c#L1163-L1176)

#### 性能特点
- **时间复杂度**：O(n)，其中n为默认值表大小
- **空间复杂度**：O(1)，不需要额外的内存分配
- **查找优化**：先进行长度比较，再进行内容比较

#### 使用场景
- 配置验证和调试
- 动态配置管理
- 键值存在性检查

**章节来源**
- [NanoKV.c:1163-1176](file://NanoKV.c#L1163-L1176)

### nkv_reset_key 和 nkv_reset_all 函数

#### 重置功能实现

##### 单键重置 (`nkv_reset_key`)
```c
nkv_err_t nkv_reset_key(const char* key)
{
    if (!key)
        return NKV_ERR_INVALID;
    const nkv_default_t* def = nkv_find_default(key);
    if (!def)
        return NKV_ERR_NOT_FOUND;
    return nkv_set(key, def->value, def->len);
}
```

##### 全量重置 (`nkv_reset_all`)
```c
nkv_err_t nkv_reset_all(void)
{
    if (!g_nkv.defaults)
        return NKV_ERR_INVALID;
    
    for (uint16_t i = 0; i < g_nkv.default_count; i++)
    {
        const nkv_default_t* d = &g_nkv.defaults[i];
        if (d->key && d->value && d->len > 0)
        {
            nkv_err_t err = nkv_set(d->key, d->value, d->len);
            if (err != NKV_OK)
                return err;
        }
    }
    return NKV_OK;
}
```

#### 数据一致性保证
1. **原子性操作**：通过`nkv_set`的二阶段提交机制确保重置操作的原子性
2. **状态机保护**：使用WRITING→VALID状态转换防止部分写入
3. **CRC校验**：重置后的数据通过CRC校验确保完整性

#### 使用注意事项
- **参数验证**：确保键名有效且存在于默认值表中
- **错误处理**：正确处理`NKV_ERR_NOT_FOUND`和`NKV_ERR_INVALID`错误
- **性能影响**：批量重置可能触发垃圾回收和空间管理操作

**章节来源**
- [NanoKV.c:1198-1224](file://NanoKV.c#L1198-L1224)

## 依赖关系分析

默认值管理API与其他系统组件的依赖关系如下：

```mermaid
graph LR
subgraph "默认值API层"
A[nkv_set_defaults]
B[nkv_get_default]
C[nkv_find_default]
D[nkv_reset_key]
E[nkv_reset_all]
end
subgraph "内部依赖"
F[nkv_sync_version]
G[nkv_find_default]
H[nkv_set]
I[nkv_exists]
end
subgraph "外部依赖"
J[KV存储API]
K[Flash操作]
L[配置版本管理]
end
A --> F
B --> J
B --> G
C --> G
D --> G
D --> H
E --> H
F --> L
F --> I
G --> J
H --> K
```

**图表来源**
- [NanoKV.c:1124-1224](file://NanoKV.c#L1124-L1224)

### 关键依赖关系
1. **nkv_sync_version**：依赖配置版本管理和KV存储API
2. **nkv_get_default**：依赖KV存储读取和默认值查找
3. **nkv_reset_key**：依赖默认值查找和KV存储写入
4. **nkv_reset_all**：依赖默认值遍历和KV存储批量写入

**章节来源**
- [NanoKV.c:1124-1224](file://NanoKV.c#L1124-L1224)

## 性能考虑

### 时间复杂度分析
- **nkv_set_defaults**：O(1) - 直接赋值操作
- **nkv_get_default**：O(1) - 优先检查Flash，平均O(1)
- **nkv_find_default**：O(n) - 线性搜索默认值表
- **nkv_reset_key**：O(1) - 直接查找和设置
- **nkv_reset_all**：O(n) - 遍历所有默认值

### 空间复杂度
- **内存占用**：仅存储默认值表指针和计数，O(1)额外空间
- **查找开销**：线性搜索，无额外内存分配
- **缓存友好**：默认值表通常较小，缓存命中率高

### 优化建议
1. **默认值表大小**：控制默认值数量，避免过大导致查找延迟
2. **键名长度**：合理设计键名长度，平衡唯一性和存储效率
3. **批量操作**：使用`nkv_reset_all`进行批量重置，减少多次调用开销

## 故障排除指南

### 常见问题及解决方案

#### 默认值未生效
**症状**：调用`nkv_set_defaults`后，`nkv_get_default`仍返回错误
**原因**：
- 未调用`nkv_scan()`完成初始化
- 默认值表指针无效
- 配置版本不匹配

**解决方案**：
```c
// 确保正确的初始化顺序
nkv_internal_init(&flash_ops);
nkv_scan();
nkv_set_defaults(defaults, count);
```

#### 键名查找失败
**症状**：`nkv_find_default`返回NULL
**原因**：
- 键名大小写不匹配
- 键名包含隐藏字符
- 默认值表未正确设置

**解决方案**：
```c
// 使用相同的键名进行查找
const nkv_default_t* def = nkv_find_default("config_key");
if (def != NULL) {
    // 正确处理默认值
}
```

#### 重置操作失败
**症状**：`nkv_reset_key`或`nkv_reset_all`返回错误
**原因**：
- 默认值表未设置
- Flash空间不足
- 键名无效

**解决方案**：
```c
// 检查默认值表状态
if (g_nkv.defaults != NULL) {
    nkv_err_t err = nkv_reset_all();
    // 处理错误
}
```

**章节来源**
- [test_nanokv.c:607-756](file://test/test_nanokv.c#L607-L756)

## 结论

NanoKV默认值管理API提供了一套完整、高效且可靠的配置管理解决方案。其核心优势包括：

1. **智能回退机制**：自动在用户配置和默认值之间进行选择
2. **版本自动同步**：支持固件升级后的配置自动更新
3. **批量重置功能**：简化配置管理操作
4. **数据一致性保证**：通过状态机和CRC校验确保数据完整性

该API特别适合嵌入式系统中的配置管理需求，能够在资源受限的环境中提供可靠的配置服务。通过合理的使用模式和最佳实践，开发者可以构建更加健壮和用户友好的嵌入式应用。

## 附录

### 配置迁移和版本兼容性

#### 配置版本管理
```c
#define NKV_SETTING_VER 1  // 配置版本号
```

#### 版本同步机制
```c
static void nkv_sync_version(void)
{
    if (!g_nkv.initialized)
        return;

    uint32_t  saved_ver = 0;
    nkv_err_t err       = nkv_get(NKV_VER_KEY, &saved_ver, sizeof(saved_ver), NULL);

    if (err != NKV_OK || saved_ver != NKV_SETTING_VER)
    {
        // 同步默认值
        if (g_nkv.defaults)
        {
            for (uint16_t i = 0; i < g_nkv.default_count; i++)
            {
                if (g_nkv.defaults[i].key && !nkv_exists(g_nkv.defaults[i].key))
                {
                    nkv_set(g_nkv.defaults[i].key, g_nkv.defaults[i].value, g_nkv.defaults[i].len);
                }
            }
        }
        
        // 更新版本号
        uint32_t new_ver = NKV_SETTING_VER;
        nkv_set(NKV_VER_KEY, &new_ver, sizeof(new_ver));
    }
}
```

#### 使用示例
```c
// 定义默认值表
static const nkv_default_t my_defaults[] = {
    NKV_DEF_STR("device_name", "MyDevice"),
    NKV_DEF_INT("timeout_ms", 5000),
    NKV_DEF_DATA("wifi_ssid", "home_network", 12)
};

// 设置默认值
nkv_set_defaults(my_defaults, NKV_DEFAULT_SIZE(my_defaults));

// 获取配置值
uint32_t timeout = 0;
uint8_t len = 0;
nkv_get_default("timeout_ms", &timeout, sizeof(timeout), &len);
```

**章节来源**
- [NanoKV.c:1124-1161](file://NanoKV.c#L1124-L1161)
- [NanoKV.h:188-192](file://NanoKV.h#L188-L192)