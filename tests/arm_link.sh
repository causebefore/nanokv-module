#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
export LC_ALL=C

out=build/arm
cpu=(-mcpu=cortex-m4 -mthumb -mfloat-abi=soft)
cmake -S . -B "$out" -G Ninja -DBUILD_TESTING=OFF \
    -DCMAKE_SYSTEM_NAME=Generic -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DCMAKE_C_COMPILER=arm-none-eabi-gcc \
    -DCMAKE_C_FLAGS="${cpu[*]} -Os -ffunction-sections -fdata-sections"
cmake --build "$out" --parallel 2

elf=$out/storage.elf
arm-none-eabi-gcc "${cpu[@]}" -Os -std=c11 -Iinclude tests/arm/main.c \
    "$out/libNanoKV.a" "$out/libNanoLog.a" -nostartfiles --specs=nano.specs --specs=rdimon.specs \
    -T tests/arm/stm32f407.ld -Wl,--gc-sections,--no-undefined,--print-memory-usage,-Map,"$out/storage.map" \
    -o "$elf"

arm-none-eabi-readelf -hA "$elf" > "$out/attributes.txt"
grep -E 'Type: +EXEC' "$out/attributes.txt"
grep -E 'Tag_CPU_arch: v7E-M' "$out/attributes.txt"
arm-none-eabi-nm "$elf" > "$out/symbols.txt"
for symbol in main nkv_init nkv_set nkv_get nlog_init nlog_write; do
    grep -E " T ${symbol}$" "$out/symbols.txt"
done
arm-none-eabi-size "$elf"
