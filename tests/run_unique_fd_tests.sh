#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
if [[ $(uname -s) != Linux ]]; then
    echo 'ERROR: Run these tests in the Linux environment.' >&2
    exit 1
fi
if [[ ! -f Utility/include/UniqueFd.hpp ]]; then
    echo 'ERROR: Utility/include/UniqueFd.hpp not found.' >&2
    exit 1
fi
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
    build_dir=$(mktemp -d /tmp/unique-fd-tests.XXXXXX)
    trap 'rm -rf -- "$build_dir"' EXIT
    "${CXX:-g++}" -std=c++17 -Wall -Wextra -Wpedantic \
        -g -I Utility/include tests/unique_fd_tests.cpp \
        -o "$build_dir/unique_fd_tests"
    test_executable="$build_dir/unique_fd_tests"
fi

"$test_executable"
