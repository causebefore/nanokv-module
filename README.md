# NanoKV & NanoLog

NanoKV 是一个专为嵌入式系统设计的超轻量级、高性能键值（Key-Value）存储库。
NanoLog 是配套的环形缓冲区追加日志模块，适用于 MCU Flash 上的日志记录。

两个模块均为纯 C（C11）实现，零动态内存分配，具有最小的内存占用、高效的读写性能以及出色的可靠性。

## 核心特性

### NanoKV — 键值存储

- **KV 存储**：支持传统的字符串键值对存储。
- **LFU 缓存**：内置最少使用频率（LFU）算法的缓存机制，显著提升热点数据读取速度。
- **增量垃圾回收（GC）**：通过增量式垃圾回收策略，将 GC 开销摊薄到常规读写中，避免系统长时间阻塞。
- **配置版本自动同步**：支持固件升级后的默认参数自动更新，确保配置项实时同步。
- **掉电安全**：采用状态机保护和 CRC 校验，确保在异常掉电情况下数据的完整性。
- **磨损均衡**：多扇区轮转管理机制，有效利用 Flash 擦写寿命，实现自动磨损均衡。
- **高度可配置**：通过 `NanoKV_cfg.h` 精细调整存储大小、GC 阈值、对齐方式等参数。

### NanoLog — 环形日志

- **环形缓冲区**：基于扇区的环形追加写入，空间满时 FIFO 淘汰最旧扇区。
- **日志级别**：支持 DEBUG / INFO / WARN / ERROR 四级日志。
- **CRC16 校验**：每条日志条目附带 CRC16 完整性校验。
- **掉电安全**：两阶段提交（WRITING → VALID），异常掉电不损坏已有数据。
- **迭代器**：按时间顺序（旧→新）遍历所有有效日志条目。
- **零动态分配**：全静态分配，适合资源受限的 MCU 环境。

## 项目结构

- `include/`：公共头文件与配置文件。
  - `NanoKV.h` / `NanoKV_cfg.h` / `NanoKV_port.h`
  - `NanoLog.h`
- `src/`：核心实现。
  - `NanoKV.c`
  - `NanoLog.c`
- `port/`：平台移植层，提供底层 Flash 读、写、擦除适配。
- `tests/`：桌面测试套件，使用内存模拟 Flash。
  - `NanoKV_test.c`
  - `NanoLog_test.c`
  - `unity/`：Unity 版本测试样例与配置。
- `build/`：本地构建产物和静态分析输出，不作为源码维护。

## 构建与测试

工具链：Clang (LLVM)，无构建系统，单文件编译。

```powershell
# 创建本地构建目录
New-Item -ItemType Directory -Force build | Out-Null

# 构建 NanoKV 测试
clang -g -I include tests/NanoKV_test.c src/NanoKV.c port/NanoKV_port.c -o build/NanoKV_test.exe

# 构建 NanoLog 测试
clang -g -I include tests/NanoLog_test.c src/NanoLog.c -o build/NanoLog_test.exe

# 运行测试
./build/NanoKV_test.exe
./build/NanoLog_test.exe
```

## MCU 验证建议

桌面测试使用 RAM 模拟 NOR Flash 的 1->0 写入语义，适合验证数据结构、CRC、GC 和掉电恢复逻辑。
上板前仍建议在目标 MCU 上做硬件在环测试，重点覆盖：

- Flash driver 的地址边界、擦除粒度、写入对齐和返回值。
- 真实掉电/复位时序：写 entry、提交 VALID、删除旧 entry、GC 迁移、扇区头写入。
- 擦写寿命与时延：扇区擦除耗时、写入阻塞时间、任务调度是否能接受。
- 编译器/架构差异：优化等级、字节序、未对齐访问策略和中断并发访问。

## 快速开始

### 1. 硬件适配

在 `port/NanoKV_port.c` 中实现底层 Flash 读写擦除接口。以下示例为 KV 和日志各预留两个 128 KiB 扇区。KV 使用 `0x08080000` 至 `0x080BFFFF`，日志使用 `0x080C0000` 至 `0x080FFFFF`。请先核对设备容量、扇区边界和固件布局，确保两个分区互不重叠，且不占用程序空间。

```c
static const nkv_flash_ops_t g_flash_ops = {
    .read         = my_flash_read,
    .write        = my_flash_write,
    .erase        = my_flash_erase,
    .base         = 0x08080000,
    .sector_size  = 128 * 1024,
    .sector_count = 2,
    .align        = 4 // 根据硬件要求设置对齐字节
};
```

### 2. 初始化

```c
// KV 初始化
if (nkv_init() == NKV_OK) {
    // 初始化成功
}

// 日志初始化
nkv_flash_ops_t log_ops = {
    .read         = my_log_flash_read,
    .write        = my_log_flash_write,
    .erase        = my_log_flash_erase,
    .base         = 0x080C0000,
    .sector_size  = 128 * 1024,
    .sector_count = 2,
    .align        = 4,
};
nlog_init(&log_ops);
```

### 3. KV 数据存取

```c
uint32_t vol = 50;
nkv_set("volume", &vol, sizeof(vol));

uint32_t read_vol;
nkv_get("volume", &read_vol, sizeof(read_vol), NULL);
```

### 4. 日志写入与读取

```c
// 写入日志
nlog_write(NLOG_LEVEL_INFO, timestamp, (const uint8_t*)"System started", 14);

// 遍历日志
nlog_iter_t iter;
nlog_entry_info_t info;
uint8_t buf[200];

nlog_iter_init(&iter);
while (nlog_iter_next(&iter, &info)) {
    if (nlog_iter_read(&info, buf, sizeof(buf)) == NKV_OK) {
        // 处理日志条目: info.level, info.timestamp, buf[0..info.data_len-1]
    }
}
```

## 配置说明

编辑 `include/NanoKV_cfg.h` 以优化功能：

- `NKV_CACHE_ENABLE`：是否启用缓存。
- `NKV_INCREMENTAL_GC`：是否启用增量 GC。
- 当前实现会在没有空闲扇区时启动增量 GC。

更新会先提交新记录，再清理旧记录。清理或后续 GC 发生 Flash 错误时，写入接口可能返回 `NKV_ERR_FLASH`，但新值已经生效。请在设备恢复后读回确认。遍历按键核对最新记录，跳过旧版本和已删除的键。

## 开源协议

本项目采用 [MIT License](LICENSE) 开源协议。
