#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
if [[ $(uname -s) != Linux ]]; then
    echo 'ERROR: Run these tests in the Linux environment.' >&2
    exit 1
fi
export LC_ALL=C TZ=UTC
# CTest передаёт готовый бинарник; самостоятельный запуск собирает его сам.
if (( $# > 1 )); then
    echo "Usage: $0 [test-executable]" >&2
    exit 2
fi
if (( $# == 1 )); then
    test_executable="$1"
    if [[ ! -x "$test_executable" ]]; then
        echo "ERROR: Test executable not found: $test_executable" >&2
        exit 1
    fi
else
    build_dir=$(mktemp -d /tmp/logging-tests.XXXXXX)
    trap 'rm -rf -- "$build_dir"' EXIT
    "${CXX:-g++}" -std=c++17 -Wall -Wextra -Wpedantic -g -pthread \
        -I Utility/include tests/logging_tests.cpp Utility/src/Utils.cpp \
        -Wl,--wrap=localtime_r -Wl,--wrap=strftime -Wl,--wrap=snprintf -Wl,--wrap=__snprintf_chk \
        -o "$build_dir/logging_tests"
    test_executable="$build_dir/logging_tests"
fi

cases=(normal_format error_suffix fatal_stderr errno_preserved errno_on_exception
       fallback_localtime fallback_strftime fallback_snprintf fallback_truncation concurrent_logging)
passed=0
for name in "${cases[@]}"; do
    timeout 15s "$test_executable" "$name"
    passed=$((passed + 1))
done
printf 'Passed %s/%s tests\n' "$passed" "${#cases[@]}"
