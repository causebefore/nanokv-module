# 项目文件清理计划

## TL;DR

> **目标**: 删除项目中的构建产物、diff文件和备份文件，保持源码目录整洁
> 
> **预计时间**: < 1 分钟
> **执行方式**: 顺序执行（不可并行）

---

## 清理清单

### 待删除文件类型

| 类型 | 文件/模式 | 数量 |
|------|----------|------|
| 可执行文件 | `*.exe` | 2+ |
| 调试符号 | `*.pdb`, `*.ilk` | 多个 |
| Diff文件 | `*.diff` | 4 |
| 备份文件 | `*.bak` | 1+ |

### 保留的文件

- 所有 `.c` / `.h` 源码文件
- 配置文件（`.clang-format`）
- 文档（`README.md`, `AGENTS.md`）
- `.vscode/` 目录
- `.qoder/` 目录（用户未要求删除）

---

## 执行步骤

### TODOs

- [x] 1. 删除构建产物

  **What to do**:
  - 删除所有 `.exe` 文件
  - 删除所有 `.pdb` 文件
  - 删除所有 `.ilk` 文件

  **Must NOT do**:
  - 不要删除任何 `.c` 或 `.h` 文件
  - 不要删除 `.vscode/` 目录
  - 不要删除 `.qoder/` 目录

  **Recommended Agent Profile**:
  - **Category**: `quick`
  - **Skills**: 无（仅需基础命令）

  **Parallelization**:
  - **Can Run In Parallel**: NO
  - **Blocked By**: None
  - **Blocks**: Task 2

  **Acceptance Criteria**:
  - [ ] 项目根目录下无 `.exe`, `.pdb`, `.ilk` 文件
  - [ ] 保留所有源码文件

- [x] 2. 删除 diff 文件

  **What to do**:
  - 删除所有 `.diff` 后缀的文件（共4个）

  **Recommended Agent Profile**:
  - **Category**: `quick`
  - **Skills**: 无

  **Parallelization**:
  - **Can Run In Parallel**: NO
  - **Blocked By**: Task 1
  - **Blocks**: Task 3

  **Acceptance Criteria**:
  - [ ] 项目根目录下无 `.diff` 文件

- [x] 3. 删除备份文件

  **What to do**:
  - 删除所有 `.bak` 后缀的文件（如 `NanoKV_test.c.bak`）

  **Recommended Agent Profile**:
  - **Category**: `quick`
  - **Skills**: 无

  **Parallelization**:
  - **Can Run In Parallel**: NO
  - **Blocked By**: Task 2
  - **Blocks**: Task 4

  **Acceptance Criteria**:
  - [ ] 项目根目录下无 `.bak` 文件

- [x] 4. 验证清理结果

  **What to do**:
  - 列出项目根目录所有文件
  - 确认仅剩必要文件

  **Recommended Agent Profile**:
  - **Category**: `quick`
  - **Skills**: 无

  **Parallelization**:
  - **Can Run In Parallel**: NO
  - **Blocked By**: Task 3
  - **Blocks**: 无

  **Acceptance Criteria**:
  - [ ] 确认清理完成
  - [ ] 显示剩余文件列表

---

## Success Criteria

清理后项目应只包含：
- ✅ C源码文件（.c, .h）
- ✅ 配置文件（.clang-format）
- ✅ 文档（README.md, AGENTS.md）
- ✅ .vscode/ 目录
- ✅ .qoder/ 目录
- ❌ 无构建产物（.exe, .pdb, .ilk）
- ❌ 无 diff 文件
- ❌ 无备份文件（.bak）

---

## 最终状态

```
microkv-module/
├── NanoKV.c
├── NanoKV.h
├── NanoKV_cfg.h
├── NanoKV_port.c
├── NanoKV_port.h
├── NanoKV_test.c
├── NanoLog.c
├── NanoLog.h
├── NanoLog_test.c
├── .clang-format
├── README.md
├── AGENTS.md
└── .vscode/
    ├── launch.json
    └── tasks.json
```
