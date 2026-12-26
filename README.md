# NanoKV & NanoLog 1.0

已发布的 `v1.0` 使用 v5 介质格式。当前分支合入了 NanoLog 恢复修复、STM32F407 移植和分区测试，沿用相同的 NanoKV 分区和记录布局。

NanoKV 是一个专为嵌入式系统设计的超轻量级、高性能键值（Key-Value）存储库。
NanoLog 是配套的环形缓冲区追加日志模块，适用于 MCU Flash 上的日志记录。

两个模块均为纯 C（C11）实现，零动态内存分配。

## 核心特性

### NanoKV — 键值存储

- 字符串键、命名空间、批量读写和版本化默认值。键最多 15 字节，值最多 255 字节，零长度表示删除。
- 启动时重建完整地址索引，每项 8 字节。默认支持 64 个用户键，另留版本键位置，默认关闭 LFU 值缓存。
- 块头从区首向上追加，键值数据从区尾向下分配。先提交新块，再标记旧块失效。默认读取时校验 CRC16。
- Flash 分为两个等大区。回收时按索引搬迁，默认回读目标区并隔离 CRC 异常值。最后提交整个目标区，随后继续原写入。
- 同步接口、分步 GC 和可选的异步挂载、写入、删除共用一个任务槽。可为指定紧急键留出索引槽和共享追加空间。

### NanoLog — 环形日志

- **环形缓冲区**：基于扇区的环形追加写入，空间满时 FIFO 淘汰最旧扇区。
- **日志级别**：支持 DEBUG / INFO / WARN / ERROR 四级日志。
- **CRC16 校验**：每条日志条目附带 CRC16 完整性校验。
- **写入恢复**：两阶段提交（WRITING → VALID）。已验证的中断场景与限制见[掉电恢复测试报告](docs/power-loss-recovery.md)。
- **迭代器**：按时间顺序（旧→新）遍历所有有效日志条目。
- **零动态分配**：全静态分配，适合资源受限的 MCU 环境。

## 项目结构

- `include/`：公共头文件与配置文件。
  - `NanoKV.h` / `NanoKV_cfg.h` / `NanoKV_port.h` / `NanoKV_stm32f407.h`
  - `NanoLog.h`
- `src/`：核心实现。
  - `NanoKV.c`
  - `NanoLog.c`
- `port/`：平台移植层，提供底层 Flash 读、写、擦除适配。
- `tests/`：桌面测试套件，使用内存模拟 Flash。
  - `NanoKV_test.c`、`NanoKV_fee_test.c`、`NanoKV_mount_test.c`、`NanoKV_jobs_test.c`、`NanoKV_port_test.c`
  - `NanoLog_test.c`
  - `unity/`：Unity 版本测试样例与配置。
- `build/`：本地构建产物和静态分析输出，不作为源码维护。

## 构建与测试

首次获取源码时，在项目父目录执行以下命令。

```sh
git clone https://github.com/causebefore/nanokv-module.git
cd nanokv-module
```

推荐用 Bash 和 Clang 运行完整回归。首次检出需要初始化仓库锁定的 Unity 依赖。使用独立的 Unity 工作目录时，如果本地已具备对应提交，可直接执行脚本，无需切换版本。

```bash
git submodule update --init -- Unity
bash tests/run_tests.sh
SANITIZE=1 bash tests/run_tests.sh
```

脚本使用 C11 及 `-Wall -Wextra -Werror`，编译或执行失败会立即停止并返回非零状态。每个测试的输出写入 `build/tests/*.log`，下一轮会更新日志。`SANITIZE=1` 需要编译器支持 AddressSanitizer 和 UndefinedBehaviorSanitizer。

- 默认、异步与紧急写入加回调和写后校验、LFU 三种配置分别运行基础、Unity、存储故障、挂载、任务五套测试。另运行 NanoLog 和 KV/日志共用 Flash 的分区隔离测试。
- 存储故障测试覆盖 2 到 16 的所有偶数扇区数，按每次编程和擦除操作逐个中断，重启后核对活动区、最新值、删除记录和后续写入。
- 平台测试链接 `port/NanoKV_port.c`，通过 `nkv_init()` 和 `nkv_init_async()` 进入。八组布局覆盖 1～128 KiB 扇区、2～32 B 对齐及不同基地址，核对 A/B 往返、跨扇区编程、每个扇区擦到一半时的恢复及重试。所有地址都映射到测试 RAM。
- 共 25 个可执行程序。基础、挂载、任务按断言计数，Unity 和存储故障按用例计数，平台按布局单独报告。以退出码判断结果。

在 Windows PowerShell 中可以单独验证基础测试，无需 Unity。

```powershell
New-Item -ItemType Directory -Force build | Out-Null
clang -std=c11 -I include tests/NanoKV_test.c src/NanoKV.c port/NanoKV_port.c -o build/NanoKV_test.exe
if ($LASTEXITCODE -ne 0) { throw "NanoKV 编译失败" }
./build/NanoKV_test.exe
if ($LASTEXITCODE -ne 0) { throw "NanoKV 测试失败" }
```

### CMake 与 CTest

可用 CMake 3.20 及以上版本进行增量构建。VS Code 的构建、测试和 CodeLLDB 调试任务使用 `build/debug`。以下命令在初始化 Unity 后执行。

```sh
cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang -DNKV_TEST_MATRIX=ON
cmake --build build/debug
ctest --test-dir build/debug --output-on-failure
```

默认构建基础、存储故障、挂载、任务、日志、Unity 和共享分区测试。`NKV_TEST_MATRIX=ON` 补齐 GC、LFU 和命名空间的八种开关组合，其中 `101` 由默认基础测试覆盖。`-DNKV_TEST_UNITY=OFF` 可跳过 Unity 和共享分区测试，`-DBUILD_TESTING=OFF` 仅编译库。CMake 使用当前检出的 Unity 源码。多种平台布局和可选回调的完整回归使用上面的 Bash 脚本。

### 持续集成和 ARM 链接

[GitHub Actions](.github/workflows/ci.yml) 和 [GitLab CI](.gitlab-ci.yml) 在推送和合并请求时执行相同的两项检查。可在仓库根目录分别复现。

```bash
git submodule update --init -- Unity
bash tests/ci_host.sh
bash tests/arm_link.sh
```

- `host` 需要 Bash、Clang、CMake 3.21 以上和 Ninja。普通回归与 ASan/UBSan 各跑 25 个程序，日志分别放在 `build/normal/`、`build/sanitized/`。CTest 矩阵输出 `build/check/ctest.xml`。故障点、重启结果及日志索引见[掉电恢复测试报告](docs/power-loss-recovery.md)。
- `arm` 需要 CMake、Ninja 和 Arm GNU Toolchain（含 newlib-nano、rdimon 和 binutils）。用 Cortex-M4 Thumb 指令集把两个库和默认平台入口链接成 `build/arm/storage.elf`，检查架构及关键符号。链接脚本将应用限制在前 512 KiB Flash 和 128 KiB SRAM。ELF 只用于链接验证，缺少板级启动和实际 Flash 驱动，不能直接烧录。

两端保留测试日志、JUnit 报告、ELF、链接映射和符号信息 7 天。原有 `bash tests/run_tests.sh` 仍默认写入 `build/tests/`。

## MCU 验证建议

桌面测试使用 RAM 模拟 NOR Flash 的 1->0 写入语义，适合验证数据结构、CRC、GC 和掉电恢复逻辑。
上板前仍建议在目标 MCU 上做硬件在环测试，重点覆盖：

- Flash driver 的地址边界、擦除粒度、写入对齐和返回值。
- 真实掉电/复位时序：写块头、写数据、提交有效标志、旧块失效、GC 搬迁和区头提交。
- 擦写寿命与时延：扇区擦除耗时、写入阻塞时间、任务调度是否能接受。
- 编译器/架构差异：优化等级、字节序、未对齐访问策略和中断并发访问。

## 快速开始

### 1. 硬件适配

`include/NanoKV_port.h` 默认采用 STM32F407 示例布局。NanoKV 使用 `0x08080000` 至 `0x080BFFFF` 的两个 128 KiB 扇区，NanoLog 保留 `0x080C0000` 至 `0x080FFFFF`。其他板型可在编译时指定 `NKV_FLASH_BASE`、`NKV_SECTOR_SIZE`、`NKV_SECTOR_COUNT` 和 `NKV_FLASH_ALIGN`。修改扇区数量时须同步核对地址范围、实际擦除单元和固件链接布局，不能与其他分区重叠。

可按工程选择以下接入方式。驱动接收绝对地址，成功返回 0，失败返回非零。每次擦除一个物理扇区，跨扇区或跨页读写由驱动负责。

- 默认配置可在初始化前调用 `nkv_port_bind(read_fn, write_fn, erase_fn)`。未绑定时使用返回错误的驱动桩。
- 板级工程可设置 `NKV_PORT_EXTERNAL_FLASH=1` 并实现 `nkv_port_read`、`nkv_port_write`、`nkv_port_erase`。
- 对于 1 MiB STM32F407 示例布局，可编入 `port/NanoKV_stm32f407.c`，启用 STM32CubeF4 HAL 的 FLASH、FLASHEx 并定义 `STM32F407xx`、`USE_HAL_DRIVER` 和 `NKV_PORT_STM32F407_HAL=1`。此模式与外部驱动互斥，按扇区 8 至 11 和 4 B 编程配置。上板前应核对实际供电、擦除电压范围和链接脚本。
- 其他布局也可以用自定义 `nkv_flash_ops_t` 调用 `nkv_internal_init()` 和 `nkv_scan()`，为 `nlog_init()` 单独提供互不重叠的日志分区。

**原来使用四个扇区存储 KV 的设备需先迁移。** 缩小分区前应按原布局导出并核对数据。NanoLog 发现 v4 KV 扇区头或 v5 区头会拒绝挂载。读取失败或非空未知分区也不会触发自动格式化。显式调用 `nlog_format()` 会清空对应分区。

### 2. 初始化

```c
#include "NanoKV_port.h"
#include "NanoLog.h"

/* 默认 STM32F407 分区，共用一套驱动。 */
nkv_err_t storage_init(void)
{
    nkv_err_t err = nkv_init();
    if (err != NKV_OK)
    {
        return err;
    }
    nkv_flash_ops_t log_ops = nkv_port_log_ops();
    return nlog_init(&log_ops);
}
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

## NanoKV v5 存储布局

**v5 不兼容旧格式。** 只有全为 `0xFF` 的空白分区会自动初始化。没有可用区头的非空分区返回 `NKV_ERR_INVALID`，读失败返回 `NKV_ERR_FLASH`。测试分区确认可以清空后，可在 `nkv_internal_init()` 成功后显式调用 `nkv_format()`。格式化会擦除原内容。请勿把挂载失败统一处理成格式化，也不要用会自动格式化未知分区的旧版固件回读 v5。

### 分区和容量

将 2 到 16 个等大的物理扇区按地址平分成 A、B 两区，扇区数须为偶数。每区可跨多个扇区，驱动应支持连续地址范围内的读写，并自行处理编程页边界。`align` 可为 2、4、8、16 或 32 字节，基地址和扇区大小均需对齐。块头、数据、提交标志和失效标志分别写入独立的编程单元。

```text
活动区低地址                                                   高地址
[区头][块头 0][块头 1] → [可用空间，至少留一个空白块头] ← [数据 1][数据 0]
           块头 1 ────── data_offset ──────────────────┘
备用区保留上一代，直到下一次换区时擦除。
```

- 区头含代次、几何参数、CRC 和独立提交标志。总计 32 B，32 字节对齐时为 64 B。
- 每个块头含 8 B 元数据（数据偏移、键长、值长、哈希和校验），加上两个独立的编程单元，分别用来提交和置旧块失效。
- 数据区紧凑存放键、值和 CRC16/MODBUS。每条记录的总开销由 `nkv_record_size(key_len, val_len)` 返回，计算公式为 `align_up(8) + 2 × align + align_up(键长 + 值长 + 2)`。原来针对连续记录的编解码接口已经移除。
- 4 字节对齐时，块头 16 B、最大记录 288 B，4 字节键配 4 字节值占 28 B。v4 同一条记录占 16 B。新格式用额外的存储容纳独立标志和数据地址。
- RAM 表项使用 23 位区内数据偏移、1 位异常标记和 16 位块头编号，另外保存键长、值长和哈希。单区最大 8 MiB，还须满足块头编号上限。位域只用于 RAM，v5 的 Flash 格式保持不变。

普通有效记录预算为单区大小减去区头、一个空白块头和一条最大记录。启用紧急写入时，另外扣除预留的追加空间及一条紧急记录的迁移空间。

| 示例（4 字节对齐） | 2 × 4 KiB | 4 × 4 KiB | 2 × 128 KiB |
| --- | ---: | ---: | ---: |
| 单个活动区，含区头 | 4,096 B | 8,192 B | 131,072 B |
| 普通有效记录上限，默认配置 | 3,760 B | 7,856 B | 130,736 B |
| 启用紧急写入，预留 68 B 追加和 68 B 迁移 | 3,624 B | 7,720 B | 130,600 B |

表中记录总量包括键、值、块头、CRC、对齐填充和内部版本键。可存键数还受索引容量限制。`nkv_get_usage()` 与 `nkv_get_stats()` 均按单个活动区计。`active_sector` 表示活动区的首扇区，`free_sectors` 为非活动区扇区数，其中可能仍有上一代数据。

`nkv_get_stats(&stats)` 从 RAM 读取计数并遍历索引统计异常项，不访问 Flash。挂载完成前仅提供校验错误计数。

| 字段 | 读数含义 |
| --- | --- |
| `used_bytes` / `free_bytes` | 已分配空间和两端之间的空隙，两者之和为 `total_bytes`。半写封尾后空隙计为 0 |
| `live_bytes` / `garbage_bytes` | 当前索引中的记录（含隔离项）和可回收的空间（含封尾）。两者加区头等于已分配空间 |
| `live_limit` / `writable_bytes` | 前者限制普通记录的存活总量，后者是当前免 GC 的追加空间，已扣除空白块头和预留。新增键还要有空槽 |
| `reserved_bytes` | 当前空隙内仍可供紧急写入的预留字节数 |
| `index_free` / `index_reserved` | 用户空槽总数和其中留给紧急键的数量。两者之差为普通新键可用的槽位数 |
| `gc_done` / `gc_total` | 当前换区已搬迁及计划搬迁的记录数，空闲时均为 0 |
| `inconsistent_entries` / `integrity_errors` | 已标记异常的键数和本次初始化以来发现的校验错误次数。反复校验同一坏值可能重复计数 |

### 写入、回收和重启

1. 参考 Fee 的块运行表，NanoKV 在 RAM 中为所有存活键保留地址。用字符串哈希排序和二分查找代替预配置块号，命中后再从 Flash 核对完整键名。表满时新增用户键返回 `NKV_ERR_INDEX_FULL`，不写入 Flash。已有键仍可更新或删除，删除后释放表项。若固件调小表容量导致挂载时无法建全索引，恢复足够的配置再挂载。
2. 先检查索引和写入后的有效数据总量。新增数据超出容量上限时返回 `NKV_ERR_NO_SPACE`。若仅是两端之间的可用空间不足，先回收，再重新定位旧值并执行原写入。
3. 普通写入依次写块头、键值数据、有效标志。提交后才发布新地址，并写旧块失效标志。删除会提交零长度值作为删除记录，防止旧块失效失败后重启读回旧值。打开 `NKV_VERIFY_ON_WRITE` 后，普通与紧急写入都回读块头、数据、提交标记和旧块失效标记。两种回读开关共用同一份 32 B 缓冲。
4. 换区时依次擦除目标区扇区、写未提交区头、按完整索引逐条校验和复制。默认每次编程后用 32 B 缓冲分片回读，检查区头、块头、数据、块有效标志和整区提交标志。比较不一致返回 `NKV_ERR_CRC`，驱动失败返回 `NKV_ERR_FLASH`。整区提交成功后再按迁移顺序重定位同一张表。上一代留到下次换区才擦除。
5. 区头最后一个编程单元全为零才表示整区提交。重启选择已提交且区头校验通过的最新 32 位代次，顺序读取低端块头并核对存活键。发现半写记录会封闭剩余空间，下一次普通写入先换区。若区提交结果无法确认，调用 `nkv_scan()` 重新挂载后再写。

`nkv_set_multi()` 在写第一项前检查参数、索引和容量，提交过程逐键进行，遇到驱动错误已完成的键仍生效。遍历回调应当场使用或复制键值，无需依赖返回顺序。配置同步在调用 `nkv_set_defaults()` 时执行，迁移回调应在此之前注册。内部键 `__nkv_ver__` 有单独的 RAM 槽位，应用应避免使用这个键名。

### 单条写入和删除结果

| 最终结果 | 调用方应如何处理 |
| --- | --- |
| `NKV_OK` | 请求已完成，包括跳过相同值的情况 |
| `NKV_ERR_COMMITTED` | 新值或删除已经生效。旧块清理失败，或提交操作报错后复读确认已提交。记录异常，避免重复执行业务操作 |
| `NKV_ERR_COMMIT_UNKNOWN` | 提交标记无法读回确认。此时未就绪，调用 `nkv_scan()` 重新挂载，读取实际值后再决定是否重试 |
| `NKV_ERR_FLASH` / `NKV_ERR_CRC` | 本条未提交，旧值保留。若内部 GC 的整区提交结果无法确认，应先重新挂载 |

同一组结果也用于 `nkv_get_job_result()` 和任务回调。批量写入遇到非 `NKV_OK` 即停止，`NKV_ERR_COMMITTED` 仅表示当前这一条已经生效，后续条目尚未执行。

### 异常值和恢复

挂载和 GC 都会读取存活记录并校验数据 CRC，即使关闭普通读取校验也一样。`nkv_get_key_status(key, &status)` 绕过 LFU 重新检查 Flash，成功时返回 `NKV_KEY_MISSING`、`NKV_KEY_VALID` 或 `NKV_KEY_INCONSISTENT` 三种状态之一。驱动读失败由函数返回 `NKV_ERR_FLASH`。

- 当键名长度、非空字符及哈希检查通过，但键值 CRC 不匹配时，默认将这一项标为异常。GC 保留原始字节和原 CRC，继续搬迁其他键。该项仍占用空间和索引，`nkv_exists()` 返回真，`nkv_get()` 返回 `NKV_ERR_CRC`，`nkv_foreach()` 跳过异常值。用可信值覆盖或删除即可解除隔离。
- 若源区读取失败或键名未通过检查，GC 停止并保留原区。挂载时遇到已提交的块头校验失败、无法识别的键名或损坏的删除记录也会报错。若提交整区时出错，先检查 `nkv_is_ready()`，未就绪时重新挂载以确认实际生效的代次。
- 关闭 `NKV_ISOLATE_CORRUPT` 时，源值 CRC 不匹配也会中止换区，遍历遇到该错误时返回 `NKV_ERR_CRC`。两种策略都不会用默认值自动覆盖异常记录。

### 资源占用

用 Clang 23.1.7 面向 Cortex-M4，指定 `-mthumb -Os -std=c11` 编译 `src/NanoKV.c`，再用 `llvm-size` 查看目标文件。这里的静态 RAM 为 `.data + .bss`，不含调用栈、驱动、应用缓冲和 NanoLog。最终固件大小以链接结果为准。

| 配置 | text | 静态 RAM |
| --- | ---: | ---: |
| v4 默认，4 项 LFU | 7,963 B | 2,528 B |
| v4 关闭 LFU | 7,319 B | 1,400 B |
| 发布前基线，默认 | 8,190 B | 1,320 B |
| 发布前基线，另开异步与紧急写入 | 9,258 B | 1,328 B |
| 1.0 默认，64 个用户键 | 8,274 B | 1,320 B |
| 1.0 另开异步与紧急写入 | 9,342 B | 1,328 B |
| 1.0 异步、紧急写入、任务回调和普通写后校验 | 9,530 B | 1,336 B |
| 1.0 关闭 GC 回读和异常隔离 | 8,178 B | 1,288 B |
| 1.0 配置 350 个用户键 | 8,282 B | 3,608 B |

`text` 使用 `llvm-size` 的汇总列，包含只读常量和 ARM 展开表。合并后的 `port/NanoKV_port.c` 默认另占 455 B 的 `text` 和 24 B 的 `.data`，启用异步与紧急写入后分别为 499 B 和 24 B，均未计入真实驱动和 C 库。应用提供的 `nkv_stats_t` 在此目标上占 76 B。每增加一个索引槽，静态 RAM 增加 8 B。

### 配置和任务调度

可在 `include/NanoKV_cfg.h` 调整宏，或编译时用 `-D` 一致地传给所有编译单元。

| 配置 | 默认 | 用途 |
| --- | --- | --- |
| `NKV_INDEX_SIZE` | 64 | 用户键硬上限。另有一个槽供版本键使用，共 65 × 8 = 520 B |
| `NKV_CACHE_ENABLE` | 0 | 可选 4 项 LFU 值缓存，适合反复读取少数热点值 |
| `NKV_INCREMENTAL_GC` | 1 | 开放 `nkv_gc_request()` 和 `nkv_gc_step(steps)` |
| `NKV_JOB_CALLBACK_ENABLE` | 0 | 开放用户任务完成与错误的统一回调 |
| `NKV_VERIFY_ON_WRITE` | 0 | 逐次回读普通和紧急记录的编程结果 |
| `NKV_VERIFY_ON_GC` | 1 | 换区时逐次回读目标区编程结果，增加读取次数。普通追加不受此开关影响 |
| `NKV_ISOLATE_CORRUPT` | 1 | 允许隔离键名检查通过但 CRC 异常的值 |
| `NKV_ASYNC_ENABLE` | 0 | 开放 `nkv_init_async()`、`nkv_scan_async()`、`nkv_set_async()` 和 `nkv_del_async()` |
| `NKV_IMMEDIATE_ENABLE` | 0 | 开放 `nkv_set_immediate_keys()`、`nkv_immediate_ready()` 和 `nkv_set_immediate()` |
| `NKV_IMMEDIATE_RESERVE` / `NKV_IMMEDIATE_MAX_VALUE` | 68 / 32 | 预留追加字节数和单次紧急值上限。实际配额至少能容纳一条最大紧急记录 |
| `NKV_SKIP_UNCHANGED` / `NKV_VERIFY_ON_READ` | 1 / 1 | 跳过相同值写入、普通读时验证 CRC。迁移始终检查源记录 CRC |

同步 `nkv_set()` 会推进到本次操作结束，触发回收时可能阻塞。对主循环耗时敏感时可启用异步模式。

平台入口 `nkv_init_async()` 在 `NanoKV_port.h` 声明。自定义驱动可在 `nkv_internal_init(&ops)` 成功后调用 `nkv_scan_async()`。受理时不会访问 Flash，主循环调用 `nkv_task()`，每次处理一个区头、一段空白检查、一个块及相关数据或一次编程。挂载完成后，确认 `nkv_get_job_result() == NKV_OK` 且 `nkv_is_ready()` 为真，再注册默认值和提交业务请求。已挂载时重复调用 `nkv_scan()` 或 `nkv_scan_async()` 会直接成功。

```c
/* 发起一次写入，受理后即可复用输入缓冲。 */
uint32_t volume = 50;
nkv_err_t accepted = nkv_set_async("volume", &volume, sizeof(volume));

/* 在主循环中周期调用，每次推进一个阶段，空闲时直接返回。 */
nkv_task();

/* 请求已受理并完成时再检查结果。 */
if (accepted == NKV_OK && !nkv_is_busy())
{
    nkv_err_t result = nkv_get_job_result();
    /* 按 result 处理本次写入结果。 */
}
```

### 主动回收和完成通知

`nkv_gc_request()` 仅受理请求，不执行 Flash 操作。返回 `NKV_OK` 后，周期调用 `nkv_task()` 或 `nkv_gc_step(steps)`。无可回收空间返回 `NKV_GC_NOT_NEEDED`，任务忙返回 `NKV_ERR_BUSY`，未挂载且空闲时返回 `NKV_ERR_INVALID`。未受理时不会发布新的任务结果。按实际空间需求安排回收，避免每次更新后都启动换区。

启用 `NKV_JOB_CALLBACK_ENABLE` 后，可在 `nkv_init_async()` 前注册 `nkv_set_job_callback(callback)`，传入 `NULL` 解除注册。注册跨挂载保留。回调签名为 `void callback(nkv_job_type_t job, nkv_err_t result)`，任务类型为 `NKV_JOB_INIT`、`NKV_JOB_SET`、`NKV_JOB_DEL` 或 `NKV_JOB_GC`。

- 每个实际启动的异步请求及显式 GC 请求结束时只通知一次，通知前已发布结果并释放任务槽。异步写入触发的内部换区不单独通知。
- 同步调用、被拒请求、已就绪时重复扫描及由 `nkv_gc_step()` 自行启动的回收均不回调。`nkv_gc_step()` 返回 1 表示回收仍在进行，返回 0 也可能是未启动。要区分是否受理，请先用 `nkv_gc_request()`。
- 单实例、不可重入。回调在任务推进的调用上下文中执行，建议记录结果并在主循环中提交下一项。每次 `nkv_task()` 至多执行一次编程或一次扇区擦除，底层驱动仍然同步。开启回读时，同一阶段可能执行多次读操作。

### 指定紧急键

```c
/* 每次冷启动挂载成功后登记一次，表和字符串由应用持有并保持不变。 */
static const char* const urgent[] = {"run_state", "fault"};
nkv_err_t registered = nkv_set_immediate_keys(urgent, 2);
```

登记成功后，仅名单中的键可调用 `nkv_set_immediate()`。缺失的紧急键各预留一个用户索引槽，删除后自动恢复预留。普通单写和批写都不能挤占预留槽。若槽位不足，登记返回 `NKV_ERR_INDEX_FULL` 并保留原名单。未登记或用 `nkv_set_immediate_keys(NULL, 0)` 清空时，任意用户键均可尝试紧急写入。

所有紧急键共享一份追加配额。默认 4 字节对齐时预留 68 B，保证就绪时有一次最大紧急记录的空间。先查询 `nkv_immediate_ready()`，再调用 `nkv_set_immediate()` 并检查结果。未登记且满表时就绪查询返回假，已有键仍可尝试更新。紧急写入不抢占任务、不擦除、不触发 GC，仍需要完成实际 Flash 编程，掉电保持时间须在目标硬件上测量。

## 开源协议

本项目采用 [MIT License](LICENSE) 开源协议。
