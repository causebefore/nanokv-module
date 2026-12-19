# MicroKV v1 方案设计

> **设计草案，尚未实现。** 当前发布接口见 [NanoKV.h](../include/NanoKV.h) 和 [NanoLog.h](../include/NanoLog.h)。本草案的 `mkv_*` 接口、扇区头与记录格式均不同于现有 NanoKV v5 介质格式。若要采用此方案，需先确定旧数据迁移和兼容策略。

## 目标

MicroKV v1 的目标是替代当前过复杂的 NanoKV 主实现，提供一个更小、更容易验证的嵌入式 Flash KV 存储模块。

v1 保留这些能力：

- 追加写入 KV：`set/get/del`
- 启动扫描恢复
- record CRC 校验
- RAM 索引缓存
- ROM 默认值表
- 可分步执行的 full GC
- 扇区轮转式磨损均衡
- 掉电安全写入状态机

v1 不做这些能力：

- 可掉电续跑的增量 GC
- value cache
- namespace
- batch
- foreach
- 默认值写入 KV Flash 区
- GC 状态持久化
- 精确持久化 `erase_count`
- 多扇区大 value

## 设计原则

- Flash 上只保存最少事实：sector header、record header、key、value、tail CRC。
- RAM 索引只是加速结构，启动后可从 Flash 全量重建。
- 更新和删除都采用“先追加新事实，再清理旧事实”的顺序。
- GC 必须先复制、后提交、再擦除；失败时旧数据仍可读。
- v1 的磨损均衡使用轮转式扇区选择，不承诺持久化精确擦除次数。
- 默认值属于固件配置，不属于 KV 数据区。

## 必须实现的接口

```c
typedef enum
{
    MKV_OK = 0,
    MKV_ERR_NOT_FOUND,
    MKV_ERR_NO_SPACE,
    MKV_ERR_INVALID,
    MKV_ERR_FLASH,
    MKV_ERR_CRC,
    MKV_ERR_UNSUPPORTED,
} mkv_err_t;

mkv_err_t mkv_init(const mkv_config_t* cfg);
mkv_err_t mkv_format(void);

mkv_err_t mkv_set(const char* key, const void* value, uint8_t len);
mkv_err_t mkv_get(const char* key, void* buf, uint8_t size, uint8_t* out_len);
mkv_err_t mkv_del(const char* key);

void      mkv_set_defaults(const mkv_default_t* defaults, uint16_t count);
mkv_err_t mkv_gc(void);
mkv_err_t mkv_gc_step(uint8_t max_records);
```

`mkv_gc_step()` 是 v1 的核心接口，用于在空闲任务中分摊 GC 迁移开销。`mkv_gc()` 是同步封装，内部循环调用
`mkv_gc_step()` 直到 GC 完成或失败，主要用于测试、格式化流程和不关心阻塞时间的场景。

## 预留接口

```c
mkv_err_t mkv_get_stats(mkv_stats_t* stats);
mkv_err_t mkv_foreach(mkv_iter_cb_t cb, void* user);
```

v1 中：

- `mkv_get_stats()` 可以只返回扇区使用量、空闲扇区数、GC 次数、本次运行擦除次数。
- `mkv_foreach()` 暂不实现，避免引入去重表和额外栈占用。

## Flash 配置

```c
typedef int (*mkv_read_fn)(uint32_t addr, void* buf, uint32_t len);
typedef int (*mkv_write_fn)(uint32_t addr, const void* buf, uint32_t len);
typedef int (*mkv_erase_fn)(uint32_t addr);

typedef struct
{
    mkv_read_fn  read;
    mkv_write_fn write;
    mkv_erase_fn erase;

    uint32_t base;
    uint32_t sector_size;
    uint8_t  sector_count;
    uint8_t  write_align;
} mkv_flash_ops_t;
```

约束：

- `sector_count >= 3`。
- `write_align >= 2`，保证 16-bit 状态字段可以作为一个写入单元提交。
- 任意写入长度在底层写 Flash 前必须整体补齐到 `write_align`。
- 单条 record 必须小于单扇区可用空间的一半，保证 GC 有迁移余量。

如果底层 Flash 只能按字节写入，端口层也必须提供“16-bit 状态提交不可被拆成两个独立用户可见状态”的保证。否则掉电时
`state` 可能停在中间值，启动恢复无法可靠区分 `PRE_WRITE`、`VALID` 和 `DELETED`。

## 扇区数据结构

v1 参考 EasyFlash 的思路，将扇区状态拆成 `store_state` 和 `dirty_state` 两个字段。

```c
#define MKV_SECTOR_MAGIC 0x4D4B5653u

#define MKV_SEC_EMPTY    0xFFFFu
#define MKV_SEC_USING    0xFFFEu
#define MKV_SEC_FULL     0xFFFCu

#define MKV_SEC_CLEAN    0xFFFFu
#define MKV_SEC_DIRTY    0xFFFEu
#define MKV_SEC_GC       0xFFFCu

typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint16_t store_state;
    uint16_t dirty_state;
    uint16_t reserved;
    uint32_t seq;
    uint16_t hdr_crc;
} mkv_sector_hdr_t;
```

说明：

- `erase_count` 不放在扇区头里，因为扇区擦除后 header 会变成 `0xFF`，历史计数会丢失。
- v1 使用 RAM 中的运行期 `erase_count[]` 作为统计，不作为持久化磨损均衡依据。
- 持久化精确擦除次数以后可以用独立 wear log 实现。

## Record 数据结构

v1 去掉 `PRE_DELETE`，record 状态只保留：

```c
#define MKV_REC_ERASED     0xFFFFu
#define MKV_REC_PRE_WRITE  0xFFFEu
#define MKV_REC_VALID      0xFFFCu
#define MKV_REC_DELETED    0x0000u

#define MKV_RECORD_MAGIC   0x4B56u
#define MKV_REC_F_TOMBSTONE 0x01u

typedef struct
{
    uint16_t state;
    uint16_t magic;
    uint8_t  key_len;
    uint8_t  val_len;
    uint8_t  flags;
    uint8_t  key_hash;
} mkv_record_hdr_t;
```

Flash 布局：

```text
[record_hdr] [key] [value] [tail_crc] [padding to write_align]
```

record 大小：

```c
record_size = ALIGN(sizeof(mkv_record_hdr_t) + key_len + val_len + sizeof(uint32_t));
```

如果选择 CRC16，则尾部 CRC 为 2 字节：

```c
record_size = ALIGN(sizeof(mkv_record_hdr_t) + key_len + val_len + sizeof(uint16_t));
```

建议 v1 使用 CRC32。相比 CRC16 多 2 字节，但能明显降低误判概率。

CRC 覆盖范围：

```text
record header 的不可变字段 + key + value
```

不可变字段包括：

```text
magic
key_len
val_len
flags
key_hash
```

CRC 不覆盖：

- `state`，因为它会从 `PRE_WRITE` 变为 `VALID`，后续也可能变为 `DELETED`。
- 尾部 padding。

这样 `key_len`、`val_len`、`flags` 被 bit-flip 修改时，CRC 会失败。

`key_hash` 只用于扫描、查找和 GC 时快速过滤候选 key。hash 命中后仍必须读取完整 key 做字符串比较，不能只依赖 hash 判断相等。

## RAM 索引缓存

v1 只做索引缓存，不做 value cache。

```c
typedef struct
{
    uint8_t  used;
    char     key[MKV_MAX_KEY_LEN];
    uint32_t record_addr;
    uint8_t  val_len;
    uint8_t  flags;
} mkv_index_entry_t;
```

说明：

- 不常驻保存 `key_hash`，查找时可临时计算，v1 也可以直接比较 key。
- 不保存 `sector_seq` 和 `record_offset`，它们可以从 `record_addr` 推导。
- 64 个 key 时可以显著减少 RAM 占用。

查找策略：

- v1 可使用线性查找，保持实现简单。
- 如果 `MKV_MAX_KEYS` 增大，再替换为 hash table。

## 默认值表

默认值表不写入 KV Flash 区。

```c
typedef struct
{
    const char* key;
    const void* value;
    uint8_t     len;
} mkv_default_t;
```

读取语义：

```text
Flash/index 有用户值 -> 返回用户值
Flash/index 没有用户值 -> 查默认值表
默认值也没有 -> MKV_ERR_NOT_FOUND
```

删除语义：

```text
mkv_del(key) 删除用户覆盖值。
如果 key 有默认值，后续 mkv_get(key) 返回默认值。
```

默认值不进入 Flash 的理由：

- 不消耗 KV 数据区空间。
- 不参与 GC。
- 不增加初始化写入和磨损。
- 固件升级后，未被用户覆盖的 key 可以自然使用新默认值。

## 主上下文

```c
typedef struct
{
    mkv_flash_ops_t flash;

    uint8_t  initialized;
    uint8_t  active_sector;
    uint32_t write_offset;
    uint32_t sector_seq;

    uint8_t  next_search_sector;

    mkv_index_entry_t index[MKV_MAX_KEYS];

    const mkv_default_t* defaults;
    uint16_t             default_count;

    uint32_t runtime_erase_count[MKV_MAX_SECTORS];
    uint32_t gc_count;
    uint32_t write_count;
} mkv_ctx_t;
```

`next_search_sector` 用于轮转选择下一个 EMPTY 扇区，避免长期偏向低编号扇区。

## 启动扫描流程

```text
1. 扫描所有 sector header。
2. 忽略 magic/hdr_crc/state 非法的扇区。
3. 按 seq 从旧到新扫描 USING/FULL 扇区。
4. 同一扇区内按 offset 从小到大扫描 records。
5. 遇到 VALID 普通 record，CRC 通过后更新 index。
6. 遇到 VALID tombstone，CRC 通过后从 index 删除该 key。
7. 遇到 PRE_WRITE，认为写入未完成，active 扇区的 write_offset 可回收到该位置。
8. 遇到 ERASED，停止扫描该扇区。
9. 选择 seq 最大且还能写入的 USING 扇区作为 active。
10. 如果没有可写 USING 扇区，则找 EMPTY 扇区创建新的 USING 扇区。
```

非法 record 处理：

- `state == ERASED`：本扇区扫描结束。
- `state == PRE_WRITE`：未完成写入，停止扫描该扇区。
- `magic` 错、长度越界、record_size 越界、CRC 错：停止扫描该扇区，避免用坏长度继续跳转。

## 写入流程

`mkv_set(key, value, len)`：

```text
1. 校验 key 非空，key_len < MKV_MAX_KEY_LEN。
2. 校验 value 非空，len <= MKV_MAX_VALUE_LEN。
3. 计算 record_size。
4. 当前 active 空间不足则调用 mkv_gc()。
5. GC 后仍不足则切换到轮转找到的 EMPTY 扇区。
6. 写 header，state = PRE_WRITE。
7. 写 key + value + tail_crc + padding。
8. 提交 state = VALID。
9. 更新 RAM index 指向新 record。
10. 尝试把旧 record 直接标记为 DELETED。
11. 若旧 record 删除失败，不返回致命错误，后续 GC 会清理。
12. 如果旧 record 存在，将旧扇区 dirty_state 标记为 DIRTY。
```

掉电恢复：

- 新 record 还没 `VALID`：旧值仍在。
- 新 record 已 `VALID`：启动扫描后新值覆盖旧值。
- 旧 record 未成功 `DELETED`：不影响结果，GC 只迁移 index 当前指向的新 record。

## 读取流程

`mkv_get(key, buf, size, out_len)`：

```text
1. 校验 key/buf/out_len。
2. 查 RAM index。
3. 命中后读取 record header。
4. 校验 state、magic、长度、flags、CRC。
5. 如果 size 不足，返回所需长度或错误码，不更新任何 value cache。
6. 未命中 index 时查 defaults。
7. 都没有则返回 MKV_ERR_NOT_FOUND。
```

v1 没有 value cache，因此不存在截断读取污染缓存的问题。

## 删除流程

`mkv_del(key)` 使用 tombstone：

```text
1. 校验 key。
2. 追加一条 key 相同、flags 带 TOMBSTONE、val_len = 0 的 VALID record。
3. 从 RAM index 删除 key。
4. 尝试把旧 record 标记为 DELETED。
5. 若 key 有默认值，后续 get 返回默认值。
```

掉电恢复：

- tombstone 未 `VALID`：旧值仍有效。
- tombstone 已 `VALID`：启动扫描后该 key 从 index 删除。
- 旧 record 删除失败：不影响结果。

## 空间管理

active 扇区空间不足时：

```text
1. 如果 free sector 数量大于 1，可以轮转切换到 EMPTY 扇区。
2. 如果 free sector 数量等于 1，最后一个 EMPTY 必须保留给 GC target。
3. active 空间不足且 free sector 数量等于 1 时，先将 active 标记为 FULL，再执行 GC。
4. GC 成功后会擦出新的 EMPTY，之后再选择写入扇区。
5. GC 后仍然没有足够空间，返回 MKV_ERR_NO_SPACE。
```

保留至少 1 个 EMPTY 扇区给 GC，普通写入不能消耗最后一个 EMPTY 扇区。否则所有扇区都变为 FULL 后，GC 找不到 target，会形成空间死锁。

## 分步 full GC

v1 的 GC 是 full GC，但可以通过 `mkv_gc_step()` 分步执行。GC 进度只保存在 RAM 中，不做持久化；如果 GC 中途掉电，启动扫描通过
sector 状态和 `seq` 重新恢复到一致状态。

`dirty_state = GC` 只用于未提交的 GC target。source 扇区不修改为 GC 状态；target 提交前，source 始终保留完整旧数据。

`mkv_gc_step()` 能分摊 record 迁移时间，但不能缩短单次物理 `erase()` 的阻塞时间。若目标 MCU 使用 128KB 等大擦除扇区，端口层需要处理
看门狗，例如在 `erase()` 内部喂狗、使用异步擦除驱动，或将 KV 区放在擦除粒度更小的存储上。

GC 选择：

- source：优先选择 `FULL + DIRTY` 扇区，其次选择 `USING + DIRTY` 扇区。
- target：从 `next_search_sector` 开始轮转选择 EMPTY 扇区。

GC 流程：

```text
1. 选择 source 扇区。
2. 选择 EMPTY target 扇区。
3. 将 target 写为 USING/GC，seq = current_seq + 1。
4. 扫描 source records。
5. 只迁移 index 当前仍指向该 record_addr 的 VALID 普通 record。
6. 不迁移 tombstone、旧值、DELETED、PRE_WRITE、CRC 错误 record。
7. 迁移全部成功后，更新 index 中被迁移 key 的 record_addr。
8. 提交 target 为 USING/CLEAN。
9. target 提交成功后，擦除 source。
10. source 重新变为 EMPTY/CLEAN。
11. gc_count++。
```

GC 失败规则：

- target 写入失败：source 保持不擦，尝试擦除 target 恢复 EMPTY，然后返回错误。
- target 空间不足：source 保持不擦，尝试擦除 target 恢复 EMPTY，然后返回 `MKV_ERR_NO_SPACE`。
- source 擦除失败：target 已包含新副本，返回 `MKV_ERR_FLASH`，下次启动扫描应能选择新副本。

关键安全规则：

```text
target 未提交为 USING/CLEAN 前，绝不擦 source。
```

如果 target 擦除恢复也失败，启动扫描必须识别 `USING/GC` 为未提交 GC target，并忽略其中记录；后续空闲时再次尝试擦除该扇区。

## GC 掉电恢复

扇区新旧判断使用带符号差值处理 `seq` 回绕：

```c
static int seq_after(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}
```

启动扫描规则：

```text
1. USING/GC 扇区视为未提交 GC target，忽略其中 records，并在后续尝试擦除。
2. source 扇区在 target 提交前保持原状态，仍按普通扇区扫描，record CRC 有效即可参与重建 index。
3. target 已提交为 USING/CLEAN，但 source 尚未擦除时，target 的 seq 更新，扫描时新副本覆盖旧副本。
4. source 擦除中掉电后，如果 header 或 record 损坏，则按非法扇区处理；已提交 target 仍然是最新数据来源。
```

## 磨损均衡

v1 使用轮转式磨损均衡：

```text
从 next_search_sector 开始查找 EMPTY target。
每次选中后，next_search_sector = selected + 1。
```

这样可以避免总是使用低编号扇区。

v1 不做持久化 `erase_count`，原因：

```text
erase_count 放在本扇区 header 中会在擦除时丢失。
单独 metadata 区会引入新的磨损均衡问题。
```

v1 可在 RAM 中统计本次运行擦除次数，仅用于调试和测试。

## 状态转换图

### Record 状态

```mermaid
stateDiagram-v2
    [*] --> 已擦除
    已擦除 --> 预写入: 写入record header
    预写入 --> 有效: 写入key/value/crc成功
    有效 --> 已删除: 被新值替换或tombstone覆盖后清理
    预写入 --> 已擦除: 启动恢复时视为空闲
```

### Sector 状态

```mermaid
stateDiagram-v2
    [*] --> 空闲干净
    空闲干净 --> 使用中干净: 选为写入扇区
    使用中干净 --> 使用中脏: 有旧record被清理
    使用中干净 --> 已满干净: 剩余空间不足
    使用中脏 --> 已满脏: 剩余空间不足
    空闲干净 --> 回收目标: 选为GC target
    回收目标 --> 使用中干净: 迁移完成并提交
    回收目标 --> 空闲干净: GC失败后擦除target
    已满脏 --> 空闲干净: target提交后擦除source
    使用中脏 --> 空闲干净: target提交后擦除source
```

### GC 状态

```mermaid
stateDiagram-v2
    [*] --> 空闲
    空闲 --> 选择源扇区: 空间不足或手动触发
    选择源扇区 --> 准备目标扇区
    准备目标扇区 --> 迁移记录
    迁移记录 --> 提交索引: 活记录全部复制完成
    提交索引 --> 擦除源扇区
    擦除源扇区 --> 完成
    迁移记录 --> 错误: 目标空间不足或Flash错误
    准备目标扇区 --> 错误: 无空闲扇区或Flash错误
    错误 --> 空闲: 保留源扇区
    完成 --> 空闲
```

## v1 测试重点

桌面 RAM Flash 测试：

- `set/get/del` 基础读写。
- 更新同一 key 后只返回最新值。
- 删除后返回默认值或 `MKV_ERR_NOT_FOUND`。
- 默认值不写入 Flash。
- 启动扫描可重建 index。
- `PRE_WRITE` 掉电恢复。
- 新 record `VALID` 后旧 record 未删除的恢复。
- tombstone 掉电恢复。
- CRC 覆盖 header 不可变字段，长度 bit-flip 必须失败。
- record 整体对齐计算正确。
- active 扇区满后切换或 GC。
- GC 只迁移 index 当前指向的记录。
- GC 目标空间不足时 source 不被擦除。
- 保留至少一个 EMPTY 扇区用于 GC。

MCU/HIL 测试：

- Flash 写入粒度对齐。
- 写 0 后不能写回 1。
- 擦除耗时和阻塞时间。
- 写 header 后复位。
- 写 value 后复位。
- 写 tail CRC 后复位。
- 提交 VALID 后复位。
- GC 迁移中复位。
- GC 擦除 source 前后复位。

## v2 预留方向

v2 再考虑：

- 可掉电续跑的持久化 GC 状态。
- 更完整的持久化 wear log。
- hash index。
- foreach。
- 可选 value cache。
