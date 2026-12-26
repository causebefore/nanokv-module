#!/usr/bin/env bash
# 在仓库根目录或任意工作目录运行。任一编译或测试失败，立即停止并返回非零值。
set -euo pipefail
cd "$(dirname "$0")/.."

compiler=${CC:-clang}
out=${NKV_TEST_OUT:-build/tests}
mkdir -p "$out"
flags=(-std=c11 -O2 -Wall -Wextra -Werror -Iinclude)
if [[ ${SANITIZE:-0} == 1 ]]; then
    flags+=(-O1 -g "-fsanitize=address,undefined" -fno-sanitize-recover=all -fno-omit-frame-pointer)
fi

# 使用主仓库记录的版本，避免本机另一个 Unity 检出改变结果或被覆盖。
unity=Unity/src
if [[ -e .git ]]; then
    revision=$(git rev-parse HEAD:Unity)
    if ! git -C Unity cat-file -e "$revision^{commit}" 2>/dev/null; then
        echo '缺少指定版本的 Unity，请先运行 git submodule update --init -- Unity' >&2
        exit 1
    fi
    git -C Unity archive "$revision" src | tar -xf - -C "$out"
    unity=$out/src
fi
if [[ ! -f $unity/unity.c ]]; then
    echo '测试需要 Unity/src/unity.c，请检出 Unity 子模块' >&2
    exit 1
fi

run_suite() {
    local name=$1
    shift
    local exe="$out/$name"
    echo "== $name =="
    "$compiler" "${flags[@]}" "$@" -o "$exe"
    if ! "$exe" > "$exe.log" 2>&1; then
        cat "$exe.log" >&2
        exit 1
    fi
    tail -n 3 "$exe.log"
}

run_kv() {
    local profile=$1
    shift
    local core=(src/NanoKV.c port/NanoKV_port.c)
    run_suite "${profile}_base" "$@" tests/NanoKV_test.c "${core[@]}"
    run_suite "${profile}_unity" "$@" -I"$unity" -Itests/unity -DUNITY_INCLUDE_CONFIG_H \
        tests/unity/test_nanokv.c "$unity/unity.c" "${core[@]}"
    local suite
    for suite in fee mount jobs; do
        run_suite "${profile}_$suite" "$@" "tests/NanoKV_${suite}_test.c" "${core[@]}"
    done
}

full=(-DNKV_ASYNC_ENABLE=1 -DNKV_IMMEDIATE_ENABLE=1 -DNKV_JOB_CALLBACK_ENABLE=1 -DNKV_VERIFY_ON_WRITE=1)
run_kv default
run_kv full "${full[@]}"
run_kv cache -DNKV_CACHE_ENABLE=1
run_suite log tests/NanoLog_test.c src/NanoLog.c
run_suite partitions -I"$unity" -Itests/unity -DUNITY_INCLUDE_CONFIG_H tests/unity/test_partitions.c \
    "$unity/unity.c" src/NanoKV.c src/NanoLog.c port/NanoKV_port.c

# 走实际 nkv_init / nkv_init_async 入口。只有驱动回调使用 RAM 模拟。
run_port() {
    local name=$1
    shift
    run_suite "port_$name" "${full[@]}" -DNKV_PORT_EXTERNAL_FLASH=1 "$@" \
        tests/NanoKV_port_test.c src/NanoKV.c port/NanoKV_port.c
}
run_port f407
run_port 4  -DNKV_FLASH_BASE=0x08040000u -DNKV_SECTOR_COUNT=4
run_port 6  -DNKV_FLASH_BASE=0x00400000u -DNKV_SECTOR_COUNT=6  -DNKV_SECTOR_SIZE=2048 -DNKV_FLASH_ALIGN=2
run_port 8  -DNKV_FLASH_BASE=0x10000000u -DNKV_SECTOR_COUNT=8  -DNKV_SECTOR_SIZE=4096 -DNKV_FLASH_ALIGN=8
run_port 10 -DNKV_FLASH_BASE=0x90000000u -DNKV_SECTOR_COUNT=10 -DNKV_SECTOR_SIZE=4096 -DNKV_FLASH_ALIGN=4
run_port 12 -DNKV_FLASH_BASE=0u          -DNKV_SECTOR_COUNT=12 -DNKV_SECTOR_SIZE=1024 -DNKV_FLASH_ALIGN=16
run_port 14 -DNKV_FLASH_BASE=0x08010000u -DNKV_SECTOR_COUNT=14 -DNKV_SECTOR_SIZE=2048 -DNKV_FLASH_ALIGN=8
run_port 16 -DNKV_FLASH_BASE=0xffff0000u -DNKV_SECTOR_COUNT=16 -DNKV_SECTOR_SIZE=4096 -DNKV_FLASH_ALIGN=32
