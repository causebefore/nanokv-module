# NanoKV 与 NanoLog

两个面向 MCU NOR Flash 的 C11 模块。NanoKV v4 保存配置，NanoLog v1 保存按时间写入的日志。两者使用同一套 Flash 回调，各自占用独立的擦除扇区。核心代码不分配堆内存，每个模块只有一个实例，调用方负责串行访问。

| 模块 | 接口 | 行为 |
| --- | --- | --- |
| NanoKV | [NanoKV.h](include/NanoKV.h) | 字符串键、二进制值、默认值、批量操作、命名空间、遍历、可选 LFU 缓存和 GC |
| NanoLog | [NanoLog.h](include/NanoLog.h) | 四级日志、CRC16 校验、从旧到新遍历，写满后按扇区淘汰最旧数据 |
| 移植层 | [NanoKV_port.h](include/NanoKV_port.h) | STM32F407 示例分区，可使用 STM32CubeF4 HAL 或绑定已有驱动 |

仓库名沿用 MicroKV。[MicroKV v1 设计草案](docs/MicroKV_v1_design.md) 描述了另一个精简方案，当前库未提供 `mkv_*` 接口。

## 桌面构建与回归

需要 CMake 3.20 或以上、Ninja 和 Clang。下列命令可在 macOS、Linux 和 Windows 的仓库根目录运行。首次初始化 Unity 需要访问 GitHub，后续构建可以离线执行。

```sh
git submodule update --init -- Unity
cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang
cmake --build build/debug
ctest --test-dir build/debug --output-on-failure
```

默认运行 NanoKV 和 NanoLog 自带测试、Unity 单元测试及两个模块共用一片模拟 Flash 的分区测试。只运行日志测试可用 `ctest --test-dir build/debug -R NanoLog --output-on-failure`。没有 Unity 时可在配置阶段加 `-DNKV_TEST_UNITY=OFF`，这会跳过两套 Unity 测试。只编译库可用 `-DBUILD_TESTING=OFF`。

完整回归还覆盖增量 GC、缓存、命名空间三项开关的全部八种组合。测试名中的三位数字按此顺序表示开关，默认的 `NanoKV_test` 覆盖 `111`。

```sh
cmake -S . -B build/check -G Ninja -DCMAKE_C_COMPILER=clang -DNKV_TEST_MATRIX=ON
cmake --build build/check
ctest --test-dir build/check --output-on-failure
```

VS Code 的默认构建和测试任务使用同样的 Debug 目录。调试需要 CodeLLDB 扩展，按 F5 后选择测试程序。

## 接入 Flash

### STM32F407 示例

以下配置仅适用于 **1 MiB 片内 Flash、供电 2.7–3.6 V** 的 STM32F407。使用前在链接脚本中为数据预留后 512 KiB，检查固件、引导程序和其他数据均未占用这些扇区。扇区和编程电压依据 [ST RM0090](https://www.st.com/resource/en/reference_manual/rm0090-stm32f4xx-reference-manual-stmicroelectronics.pdf) 及 [STM32F4 HAL 手册](https://www.st.com/resource/en/user_manual/dm00105879-description-of-stm32f4-hal-and-lowlayer-drivers-stmicroelectronics.pdf)。

| 分区 | 扇区 | 起止地址，含末地址 | 容量 |
| --- | --- | --- | --- |
| NanoKV | 8、9 | `0x08080000` – `0x080BFFFF` | 256 KiB |
| NanoLog | 10、11 | `0x080C0000` – `0x080FFFFF` | 256 KiB |

**旧版四扇区 KV 需要先迁移。** 旧配置可能把最新键值写在扇区 10、11。升级前用原配置读出并核对数据，确认新 KV 区足够容纳，再按新布局导入和读回。直接缩小 KV 区会让后两个扇区的键不可见。日志初始化发现 KV 扇区会拒绝写入，切勿用格式化绕过报错。

将 `src/NanoKV.c`、`src/NanoLog.c` 和 `port/` 下两个 C 文件加入已有 STM32CubeF4 工程，添加 `include/` 搜索路径。启用 HAL FLASH 模块及其 FLASH、FLASHEx 源文件，定义 `STM32F407xx`、`USE_HAL_DRIVER` 和 `NKV_PORT_STM32F407_HAL=1`。在 HAL 初始化后调用以下函数。

```c
#include "NanoKV_port.h"
#include "NanoLog.h"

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

默认构建不启用 HAL。使用相同分区布局和已有驱动时，先调用 `nkv_port_bind(read_fn, write_fn, erase_fn)`，再调用上述函数。未绑定驱动且未启用 HAL 时，`nkv_init()` 返回 `NKV_ERR_INVALID`。

### 其他平台

可单独编译所需的 `src/NanoKV.c` 或 `src/NanoLog.c`。按 [nkv_flash_ops_t](include/NanoKV.h) 分别填写地址、扇区大小、扇区数量、写对齐和回调。KV 依次调用 `nkv_internal_init(&kv_ops)`、`nkv_scan()`，日志调用 `nlog_init(&log_ops)`。检查每一步的返回值。

- 回调接收绝对地址。读取允许任意字节长度，写入按配置的粒度对齐，擦除接收扇区首地址。返回 0 表示成功。
- 驱动必须支持同一编程单元多次清位，才能将状态从 `WRITING` 提交为 `VALID`。按硬件手册确认编程粒度、供电及擦除阻塞时间。
- 只自动初始化全为 `0xFF` 的空白分区。找不到有效头且分区非空时返回 `NKV_ERR_INVALID`。遇到 `NKV_ERR_FLASH` 时先排查底层驱动，再重新扫描。显式调用 `nkv_format()` 或 `nlog_format()` 会清除对应分区的数据。

## 存取示例

```c
#include "NanoLog.h"

nkv_err_t save_volume(uint32_t volume, uint32_t timestamp)
{
    nkv_err_t err = nkv_set_u32("volume", volume);
    if (err != NKV_OK)
    {
        return err;
    }
    return nlog_write(NLOG_LEVEL_INFO, timestamp, &volume, sizeof(volume));
}
```

读取用 `nkv_get_u32("volume", &volume)`，删除用 `nkv_del("volume")`。日志从 `nlog_iter_init` 开始，反复调用 `nlog_iter_next` 获取元数据，再用 `nlog_iter_read` 读取并校验内容。时间戳单位由应用定义。两次写入独立提交，日志写失败不会回滚已保存的配置。

更新会先提交新值，再清理旧记录和推进 GC。后两步发生 Flash 错误时，写入接口可能返回 `NKV_ERR_FLASH`，此时新值可能已经生效，需在驱动恢复后重新扫描并读回确认。批量写入按记录提交。

## 配置与兼容性

配置见 [NanoKV_cfg.h](include/NanoKV_cfg.h)。默认键名占 1–15 字节，命名空间前缀和分隔符也计入长度。值最多 255 字节，零长度代表删除。日志载荷最多 200 字节。

- `NKV_CACHE_ENABLE` 控制 LFU 值缓存。缓存命中时直接返回缓存内容。验证重启恢复时应重新初始化。
- 所有扇区都投入使用后，GC 先扫描最旧非活动扇区的记录头，确认迁移空间足够后再开始复制。`NKV_INCREMENTAL_GC=1` 时每次写入最多推进 `NKV_GC_ENTRIES_PER_WRITE` 步，也可调用 `nkv_gc_step`。设为 0 时，同步回收整个源扇区。旧的百分比阈值从未参与判断，本版已移除。
- `NKV_NS_ENABLE` 控制命名空间接口。库与调用方必须使用一致的配置并一起重新编译。现有 Flash 记录编码保持不变。

桌面测试模拟 NOR Flash 的清位规则和读写擦除故障。上板仍需验证实际分区、写入对齐、掉电重启、日志轮转和 GC 擦除时延。

## 许可

项目使用 [MIT 许可证](LICENSE)。Unity 子模块沿用其上游许可。
