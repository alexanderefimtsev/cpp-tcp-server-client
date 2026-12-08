#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
if [[ $(uname -s) != Linux ]]; then
    echo 'ERROR: Run these tests in the Linux environment.' >&2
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
    build_dir=$(mktemp -d /tmp/signal-fd-tests.XXXXXX)
    trap 'rm -rf -- "$build_dir"' EXIT
    "${CXX:-g++}" -std=c++17 -Wall -Wextra -Wpedantic -g -pthread \
        -I Socket/include -I Utility/include \
        tests/signal_fd_tests.cpp Socket/src/SignalFd.cpp \
        -Wl,--wrap=signalfd -Wl,--wrap=pthread_sigmask \
        -o "$build_dir/signal_fd_tests"
    test_executable="$build_dir/signal_fd_tests"
fi

cases=(mask_restore fd_flags_and_close errno_preserved signalfd_failure
       sigmask_failure signal_delivery exception_unwind nested_scopes)
passed=0
for name in "${cases[@]}"; do
    timeout 10s "$test_executable" "$name"
    passed=$((passed + 1))
done
printf 'Passed %s/%s tests\n' "$passed" "${#cases[@]}"
