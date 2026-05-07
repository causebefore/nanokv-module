# NanoLog日志模块

<cite>
**本文档引用的文件**
- [NanoLog.h](file://NanoLog.h)
- [NanoLog.c](file://NanoLog.c)
- [NanoKV.h](file://NanoKV.h)
- [NanoKV.c](file://NanoKV.c)
- [NanoKV_cfg.h](file://NanoKV_cfg.h)
- [NanoKV_port.h](file://NanoKV_port.h)
- [NanoKV_port.c](file://NanoKV_port.c)
- [NanoLog_test.c](file://NanoLog_test.c)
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
NanoLog是一个专为嵌入式系统设计的轻量级Flash日志存储库，采用环形缓冲区架构，支持多扇区FIFO循环写入、变长日志条目、掉电安全的两阶段提交协议（WRITING→VALID）、MODBUS CRC16校验、双向迭代遍历以及零动态内存分配。它通过复用NanoKV的Flash操作接口，实现与KV存储模块的统一Flash资源管理。

## 项目结构
该项目采用模块化设计，主要包含以下文件：
- NanoLog核心实现：NanoLog.h/NanoLog.c
- NanoKV基础库：NanoKV.h/NanoKV.c及配置文件
- 移植层：NanoKV_port.h/NanoKV_port.c
- 测试套件：NanoLog_test.c
- README文档：README.md

```mermaid
graph TB
subgraph "应用层"
APP[应用程序]
end
subgraph "日志模块"
NLOG[NanoLog<br/>日志API]
NLOG_IMPL[NanoLog实现]
end
subgraph "KV存储模块"
NKV[NanoKV<br/>KV存储API]
NKV_IMPL[NanoKV实现]
CFG[NanoKV配置]
PORT[移植层]
end
subgraph "硬件抽象层"
FLASH[Flash设备]
end
APP --> NLOG
NLOG --> NLOG_IMPL
NLOG_IMPL --> NKV_IMPL
NKV --> NKV_IMPL
NKV_IMPL --> PORT
PORT --> FLASH
```

**图表来源**
- [NanoLog.h:1-137](file://NanoLog.h#L1-L137)
- [NanoKV.h:1-195](file://NanoKV.h#L1-L195)
- [NanoKV_port.h:1-27](file://NanoKV_port.h#L1-L27)

**章节来源**
- [NanoLog.h:1-137](file://NanoLog.h#L1-L137)
- [NanoKV.h:1-195](file://NanoKV.h#L1-L195)
- [NanoKV_port.h:1-27](file://NanoKV_port.h#L1-L27)

## 核心组件
NanoLog模块的核心组件包括：

### 数据结构与常量
- **日志级别枚举**：DEBUG/INFO/WARN/ERROR四个级别
- **扇区头结构**：包含魔数和扇区序号
- **条目头结构**：包含状态、全局序号、时间戳、级别和数据长度
- **迭代器结构**：支持双向遍历的游标
- **统计信息结构**：提供容量、使用量、条目数等统计

### 关键常量
- 魔数：0x4C47（"LG"）
- 状态常量：ERASED(0xFFFF)、WRITING(0xFFFE)、VALID(0xFFFC)
- 头部尺寸：扇区头4字节，条目头12字节
- 最大数据长度：200字节
- CRC校验：MODBUS CRC16

**章节来源**
- [NanoLog.h:30-98](file://NanoLog.h#L30-L98)

## 架构概览
NanoLog采用分层架构设计，通过复用NanoKV的Flash操作接口实现统一的存储管理。

```mermaid
sequenceDiagram
participant APP as 应用程序
participant NLOG as NanoLog API
participant NKV as NanoKV实现
participant PORT as 移植层
participant FLASH as Flash设备
APP->>NLOG : 初始化/写入/读取
NLOG->>NKV : 调用Flash操作
NKV->>PORT : 调用移植函数
PORT->>FLASH : 执行实际Flash操作
FLASH-->>PORT : 返回操作结果
PORT-->>NKV : 返回操作结果
NKV-->>NLOG : 返回操作结果
NLOG-->>APP : 返回最终结果
```

**图表来源**
- [NanoLog.c:101-241](file://NanoLog.c#L101-L241)
- [NanoKV.c:837-902](file://NanoKV.c#L837-L902)
- [NanoKV_port.c:54-88](file://NanoKV_port.c#L54-L88)

## 详细组件分析

### 初始化与恢复流程
NanoLog的初始化过程包含参数验证、扇区扫描、状态恢复和最旧扇区确定等步骤。

```mermaid
flowchart TD
START([初始化入口]) --> PARAM[参数验证]
PARAM --> SCAN[扫描所有扇区]
SCAN --> FOUND{发现有效扇区?}
FOUND --> |否| FORMAT[格式化扇区]
FOUND --> |是| ACTIVE[确定活动扇区]
ACTIVE --> OFFSET[计算写入偏移]
OFFSET --> MAXSEQ[确定最大序号]
MAXSEQ --> OLDEST[确定最旧扇区]
OLDEST --> DONE[初始化完成]
FORMAT --> DONE
```

**图表来源**
- [NanoLog.c:101-241](file://NanoLog.c#L101-L241)

**章节来源**
- [NanoLog.c:101-241](file://NanoLog.c#L101-L241)

### 写入流程与两阶段提交
NanoLog采用两阶段提交协议确保掉电安全：先写入WRITING状态，再原子性更新为VALID状态。

```mermaid
sequenceDiagram
participant APP as 应用程序
participant NLOG as NanoLog
participant FLASH as Flash设备
APP->>NLOG : nlog_write(level, timestamp, data, len)
NLOG->>NLOG : 参数验证
NLOG->>NLOG : 计算条目大小
NLOG->>NLOG : 检查扇区切换需求
NLOG->>FLASH : 写入条目(状态=WRITING)
FLASH-->>NLOG : 写入成功
NLOG->>FLASH : 更新状态为VALID
FLASH-->>NLOG : 更新成功
NLOG->>NLOG : 更新内部状态
NLOG-->>APP : 返回NKV_OK
```

**图表来源**
- [NanoLog.c:278-358](file://NanoLog.c#L278-L358)

**章节来源**
- [NanoLog.c:278-358](file://NanoLog.c#L278-L358)

### 迭代器实现与双向遍历
NanoLog提供从最旧到最新的正向迭代器，支持高效遍历所有有效日志条目。

```mermaid
classDiagram
class nlog_iter_t {
+uint8_t sector_idx
+uint32_t sector_offset
+uint8_t finished
+uint8_t direction
}
class nlog_entry_info_t {
+uint32_t seq
+uint32_t timestamp
+uint8_t level
+uint8_t data_len
+uint32_t flash_addr
}
class nlog_instance_t {
+nkv_flash_ops_t flash
+uint8_t initialized
+uint8_t active_sector
+uint16_t sector_seq
+uint32_t write_offset
+uint32_t next_seq
+uint8_t oldest_sector
}
nlog_iter_t --> nlog_entry_info_t : "生成"
nlog_instance_t --> nlog_iter_t : "管理"
```

**图表来源**
- [NanoLog.h:71-110](file://NanoLog.h#L71-L110)

**章节来源**
- [NanoLog.h:71-110](file://NanoLog.h#L71-L110)
- [NanoLog.c:360-460](file://NanoLog.c#L360-L460)

### 统计功能实现
NanoLog提供完整的统计信息收集，包括条目计数、使用字节数、总容量等。

**章节来源**
- [NanoLog.c:512-570](file://NanoLog.c#L512-L570)

### CRC16校验机制
NanoLog使用MODBUS CRC16算法确保数据完整性，支持读取时的可选校验。

**章节来源**
- [NanoLog.c:29-40](file://NanoLog.c#L29-L40)
- [NanoLog.c:462-510](file://NanoLog.c#L462-L510)

## 依赖分析

### 与NanoKV的集成关系
NanoLog通过复用NanoKV的Flash操作接口实现统一的存储管理：

```mermaid
graph LR
subgraph "NanoLog"
NLOG_API[NanoLog API]
NLOG_IMPL[NanoLog实现]
end
subgraph "NanoKV"
NKV_API[NanoKV API]
NKV_IMPL[NanoKV实现]
NKV_OPS[nkv_flash_ops_t]
end
subgraph "移植层"
PORT_IMPL[移植实现]
end
subgraph "Flash设备"
FLASH_DEV[Flash设备]
end
NLOG_API --> NLOG_IMPL
NLOG_IMPL --> NKV_IMPL
NKV_IMPL --> NKV_OPS
NKV_OPS --> PORT_IMPL
PORT_IMPL --> FLASH_DEV
```

**图表来源**
- [NanoLog.h:21](file://NanoLog.h#L21)
- [NanoKV.h:82-97](file://NanoKV.h#L82-L97)

### 关键依赖关系
- NanoLog.h依赖NanoKV.h提供的Flash操作接口定义
- NanoLog.c实现依赖NanoKV.c中的Flash操作函数
- 移植层提供具体的Flash读写擦除实现
- 配置文件控制运行时行为

**章节来源**
- [NanoLog.h:21](file://NanoLog.h#L21)
- [NanoKV.h:82-97](file://NanoKV.h#L82-L97)

## 性能考虑

### 存储布局优化
- **对齐策略**：所有头部和条目按Flash对齐要求进行对齐，减少不必要的写操作
- **扇区对齐**：扇区头按扇区大小对齐，确保快速定位
- **变长条目**：支持1-200字节数据，平衡存储效率和灵活性

### 写入性能优化
- **两阶段提交**：避免部分写入导致的数据损坏
- **扇区轮转**：FIFO策略确保新数据优先存储
- **批量写入**：连续写入时利用扇区剩余空间

### 读取性能优化
- **零动态分配**：所有内存静态分配，适合MCU环境
- **迭代器缓存**：避免重复解析Flash内容
- **CRC校验可选**：根据需求启用或禁用校验

## 故障排查指南

### 常见问题诊断
1. **初始化失败**：检查Flash参数配置和硬件连接
2. **写入失败**：验证扇区空间和Flash状态
3. **读取异常**：确认CRC校验设置和数据完整性
4. **迭代器问题**：检查遍历方向和边界条件

### 调试建议
- 启用详细的日志输出
- 使用测试套件验证基本功能
- 检查Flash操作的返回码
- 验证扇区状态和序列号

**章节来源**
- [NanoLog_test.c:240-853](file://NanoLog_test.c#L240-L853)

## 结论
NanoLog日志模块通过精心设计的环形缓冲区架构、可靠的掉电安全机制和高效的Flash操作接口，为嵌入式系统提供了高性能的日志存储解决方案。其与NanoKV模块的深度集成实现了统一的存储资源管理，而零动态内存分配的设计使其非常适合资源受限的MCU环境。

## 附录

### API参考

#### 初始化相关
- `nlog_init(const nkv_flash_ops_t* ops)` - 初始化并扫描恢复
- `nlog_format(void)` - 格式化全部日志扇区

#### 写入操作
- `nlog_write(nlog_level_t level, uint32_t timestamp, const void* data, uint8_t len)` - 写入日志条目

#### 读取与遍历
- `nlog_iter_init(nlog_iter_t* iter)` - 初始化迭代器(旧→新)
- `nlog_iter_next(nlog_iter_t* iter, nlog_entry_info_t* info)` - 获取下一条
- `nlog_iter_read(const nlog_entry_info_t* info, void* buf, uint8_t size)` - 读取数据

#### 统计查询
- `nlog_get_stats(nlog_stats_t* stats)` - 获取统计信息

#### 内部访问
- `nlog_get_instance(void)` - 获取内部实例指针

### 配置选项
- `NLOG_VERIFY_ON_READ` - 读取时CRC校验开关
- `NLOG_MAX_DATA_LEN` - 最大数据长度限制

**章节来源**
- [NanoLog.h:112-131](file://NanoLog.h#L112-L131)
- [NanoKV_cfg.h:26-29](file://NanoKV_cfg.h#L26-L29)