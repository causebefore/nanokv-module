# AGENTS.md — NanoKV & NanoLog

Lightweight embedded storage modules for Flash memory. Pure C (C11), targeting
MCU platforms (STM32, etc.) with RAM-simulation test harnesses for desktop.

- **NanoKV** — Key-Value store with LFU cache, incremental GC, wear leveling
- **NanoLog** — Ring-buffer append-only log with FIFO eviction, CRC16 integrity

## Project Structure

```
include/
  NanoKV.h        # Public API: KV, cache, GC, default-value, iterator
  NanoKV_cfg.h    # Compile-time configuration (key/value sizes, cache, GC)
  NanoKV_port.h   # Platform abstraction interface (nkv_init, nkv_task)
  NanoLog.h       # Log module API: write, iterate, stats, format
src/
  NanoKV.c        # KV implementation
  NanoLog.c       # Log implementation
port/
  NanoKV_port.c   # Platform-specific Flash read/write/erase (stub for STM32F407)
tests/
  NanoKV_test.c   # KV test suite with in-memory Flash simulation
  NanoLog_test.c  # Log test suite with in-memory Flash simulation
  unity/          # Unity-based KV test sample and config
build/            # Local executables, PDB/ILK files, and analyzer output
.clang-format     # Authoritative code formatter config (clang-format 21)
```

## Build & Test Commands

Toolchain: Clang (LLVM) on Windows. No build system (Makefile/CMake) — single-file compilation.

```bash
# Create local build directory
New-Item -ItemType Directory -Force build | Out-Null

# Build NanoKV test executable (from project root)
clang -g -I include tests/NanoKV_test.c src/NanoKV.c port/NanoKV_port.c -o build/NanoKV_test.exe

# Build NanoLog test executable
clang -g -I include tests/NanoLog_test.c src/NanoLog.c -o build/NanoLog_test.exe

# Run all tests
./build/NanoKV_test.exe
./build/NanoLog_test.exe

# Format all source files
clang-format -i src/NanoKV.c include/NanoKV.h include/NanoKV_cfg.h port/NanoKV_port.c include/NanoKV_port.h tests/NanoKV_test.c
clang-format -i src/NanoLog.c include/NanoLog.h tests/NanoLog_test.c
```

There is no test framework — tests use a custom `TEST_ASSERT` macro that prints `[PASS]`/`[FAIL]`
and tracks `g_test_pass`/`g_test_fail` counters. Exit code is 0 on all pass, -1 on any failure.

Single test functions are `static void test_*()` in `tests/NanoKV_test.c` / `tests/NanoLog_test.c` — to run one test, comment
out the others in `main()` or add conditional compilation. There is no test runner CLI filter.

## Code Style Guidelines

### Formatter

All formatting is governed by `.clang-format`. Always run `clang-format -i` before committing.
Key settings:

- **Column limit**: 120 characters
- **Indent**: 4 spaces (no tabs)
- **Brace style**: Allman — braces on their own line for all constructs
- **Pointer alignment**: Left (`int* ptr`, not `int *ptr`)
- **Line ending**: LF

### Brace Style (Allman — strictly enforced)

```c
if (condition)
{
    // body
}
else
{
    // body
}

static void function_name(void)
{
    // body
}
```

Every `if`, `for`, `while`, `switch`, function, struct, enum opens brace on a new line.
No single-line blocks, no single-line functions, no single-line if/else.

### Naming Conventions

| Entity              | Convention               | Example                        |
|---------------------|--------------------------|--------------------------------|
| Public functions    | `nkv_` prefix, snake_case | `nkv_set`, `nkv_get`           |
| Public types        | `nkv_` prefix, `_t` suffix | `nkv_err_t`, `nkv_entry_t`    |
| Public macros       | `NKV_` prefix, UPPER_CASE | `NKV_MAX_KEY_LEN`, `NKV_OK`   |
| Static functions    | snake_case, no prefix    | `find_key`, `cache_find`       |
| Static globals      | `g_` prefix              | `g_nkv`, `g_nlog`              |
| Struct members      | snake_case               | `key_len`, `sector_size`       |
| Local variables     | snake_case, short        | `idx`, `addr`, `klen`, `buf`   |
| Internal macros     | `SECTOR_ADDR()`, `ALIGN()` | Uppercase, no prefix          |
| Config macros       | `NKV_` prefix            | `NKV_CACHE_ENABLE`             |

### Include Order

Enforced by `.clang-format` with `IncludeBlocks: Regroup`:

1. **Module's own header** first (`NanoKV.h` in `NanoKV.c`)
2. Project headers (double-quoted)
3. Standard C library headers (angle-bracketed: `<stdint.h>`, `<string.h>`)

Always separate groups with a blank line.

### Types

- Use fixed-width integers from `<stdint.h>`: `uint8_t`, `uint16_t`, `uint32_t`
- Return `nkv_err_t` enum for all fallible operations
- Use `uint8_t` for booleans (0/1), not `_Bool` or `bool`
- Struct typedefs: `typedef struct { ... } nkv_xxx_t;`
- Pack structs with `NKV_PACKED` macro for on-flash layouts

### Alignment (clang-format enforced)

Consecutive assignments, declarations, macros, and bit-fields are vertically aligned:

```c
static nkv_instance_t g_nkv = {0};
static void           nkv_sync_version(void);
static nkv_err_t      update_entry_state(uint32_t addr, uint16_t state);
```

### Error Handling

- All public APIs return `nkv_err_t` (enum: `NKV_OK`, `NKV_ERR_NOT_FOUND`, etc.)
- Check parameters at function entry, return `NKV_ERR_INVALID` early
- Flash operation failures return `NKV_ERR_FLASH`
- Use `NKV_ASSERT()` for invariant violations (traps in debug, no-op in release)
- Use `NKV_LOG_I()`/`NKV_LOG_E()` for informational/error logging (configurable via `NKV_cfg.h`)
- Never use `assert.h` directly — use the project's `NKV_ASSERT` macro

### Conditional Compilation

Feature gates via `NKV_cfg.h`:

```c
#if NKV_CACHE_ENABLE
    // LFU cache code
#endif

#if NKV_INCREMENTAL_GC
    // Incremental GC code
#endif
```

Always guard feature-specific code, structs, and API declarations with these macros.

### Comments

- Section separators: `/* ==================== Section Name ==================== */`
- Chinese comments are the norm (this is a Chinese-authored project)
- Doxygen-style `@file`, `@brief`, `@details` in file headers
- Inline comments explain "why", not "what"

### Function Signatures

- `static` for all internal functions
- `void` in empty parameter lists: `nkv_format(void)`, not `nkv_format()`
- Output parameters as last args: `nkv_get(key, buf, size, out_len)`
- Callback typedefs: `typedef int (*nkv_read_fn)(uint32_t addr, uint8_t* buf, uint32_t len);`

### Memory & Safety

- No dynamic allocation (`malloc`/`free`) — everything is statically allocated
- `static` buffers for internal scratch space (e.g., `static uint8_t buf[MAX_ENTRY_SIZE]`)
- CRC16 (MODBUS) for data integrity verification
- Two-phase commit (WRITING -> VALID) for power-fail safety
- Flash base address is 0 in tests, real address (e.g., `0x08080000`) in production port

### Test Patterns

Test functions follow this structure:

```c
static void test_feature_name(void)
{
    printf("\n=== N. Test Description ===\n");

    // Setup
    // Action
    // Assert with TEST_ASSERT(condition, "description");

    print_usage();  // Print storage usage at end
}
```

Register new tests in `main()` by adding a call. Use `#if NKV_FEATURE` guards for
feature-dependent tests. The test harness uses `g_flash[TEST_FLASH_SIZE]` as simulated Flash
with `mock_flash_read/write/erase` implementations.

### Architecture Awareness

- **Single global instance**: `static nkv_instance_t g_nkv` — not reentrant
- **Port layer pattern**: `port/NanoKV_port.c` implements `nkv_init()` which calls `nkv_internal_init()` + `nkv_scan()`
- **State machine**: `ERASED -> WRITING -> VALID -> DELETED` (bits cleared, never set). Reads also accept legacy `PRE_DEL` records.
- **Append-only**: Updates write new entry then invalidate old — no in-place modification
- **GC**: Full compaction or incremental (configurable). Migrates VALID entries only.
