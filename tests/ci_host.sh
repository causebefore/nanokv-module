#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
export CC=${CC:-clang}

NKV_TEST_OUT=build/normal SANITIZE=0 bash tests/run_tests.sh
NKV_TEST_OUT=build/sanitized SANITIZE=1 bash tests/run_tests.sh

cmake -S . -B build/check -G Ninja -DCMAKE_C_COMPILER="$CC" -DNKV_TEST_MATRIX=ON
cmake --build build/check --parallel 2
ctest --test-dir build/check --no-tests=error --output-on-failure --output-junit ctest.xml
