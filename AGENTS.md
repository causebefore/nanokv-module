# NanoKV 与 NanoLog 开发约定

使用简体中文交流。先说结果，再说明验证范围和遗留问题。

## 项目边界

- 当前实现为 C11 的 NanoKV 1.0（v5 介质格式）和 NanoLog v1，分别使用 `nkv_*` 和 `nlog_*` 接口。仓库和项目目录名为 `nanokv-module`。
- `docs/MicroKV_v1_design.md` 是未实现的替代方案。修改现有代码时保持公开接口和 Flash 布局兼容，变更格式前说明迁移方案。
- `include/` 放 API 和配置，`src/` 放核心实现，`port/` 放平台适配。硬件约束和首次接入步骤见 [README.md](README.md)。
- `Unity/` 是固定版本的上游子模块，`tests/unity/` 是本项目维护的测试。不要编辑上游文件或提交本机构建产物、分析结果、自动生成的 IDE 索引。

## 存储约束

- 两个模块各有一个全局实例。调用方负责串行访问。使用静态存储和有界栈缓冲区，避免堆分配。
- 两个分区不能共享擦除扇区。Flash 回调以 0 表示成功，遵守 NOR 编程只能清位的约束。真实板卡操作需另行确认。
- NanoKV 先写块头和数据，再写独立提交标志，最后标记旧记录失效。按完整 RAM 索引迁移，全区提交后切换。不得用旧 v4 记录状态解析 v5。
- 只对确认全空的分区自动建区。读取失败返回 `NKV_ERR_FLASH`，不得据此格式化、覆盖已有值或擦除 GC 源扇区。
- GC 只迁移键的最新有效记录。NanoLog 按旧到新迭代，校验内容时调用 `nlog_iter_read`。
- 可失败的读写操作遵循 `nkv_err_t` 约定。查询、迭代、统计等接口以头文件的返回类型为准。

## 构建与验证

在仓库根目录执行以下命令。首次检出需要初始化 Unity。

```sh
git submodule update --init -- Unity
cmake -S . -B build/check -G Ninja -DCMAKE_C_COMPILER=clang -DNKV_TEST_MATRIX=ON
cmake --build build/check
ctest --test-dir build/check --output-on-failure
bash tests/run_tests.sh
```

- `nkv_task()` 位于核心文件，平台层负责驱动接入。保持 `nkv_`、`nlog_` 公共命名、`NKV_` 配置开关和现有对齐约定。
- `tests/NanoKV_test.c` 和 `tests/NanoLog_test.c` 使用自带断言。Unity 单元测试与共享分区测试在 `tests/unity/`。新增用例要注册到对应的 `main(void)`。
- 涉及写入、扫描或 GC 时，用 RAM 模拟层复现具体失败，验证操作返回值及重启后的实际内容。不要把断言次数当成测试函数数量。
- 代码风格以 `.clang-format` 为准，使用 Allman 大括号、4 空格缩进和 LF。提交前对改动的 C 文件和头文件运行 `clang-format -i`，再检查 `git diff --check`。
- 提交或推送按用户授权执行。保留其他工作树和已有暂存内容。
