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
    build_dir=$(mktemp -d /tmp/event-loop-send-tests.XXXXXX)
    trap 'rm -rf -- "$build_dir"' EXIT
    "${CXX:-g++}" -std=c++17 -Wall -Wextra -Wpedantic -g -pthread \
        -I Socket/include -I Reactor/include -I Utility/include \
        tests/event_loop_send_tests.cpp Socket/src/EventLoop.cpp \
        Socket/src/ConnectionManager.cpp Socket/src/WorkerPool.cpp Utility/src/Utils.cpp \
        Reactor/src/EpollPoller.cpp -Wl,--wrap=send -Wl,--wrap=epoll_ctl -o "$build_dir/event_loop_send_tests"
    test_executable="$build_dir/event_loop_send_tests"
fi

passed=0
cases=(result_partial queue_partial queue_result_overlap result_epipe queue_epipe
       modify_request_failure modify_result_failure modify_queue_failure
       modify_finish_queue_failure add_failure modify_state_failure delete_failure)
for name in "${cases[@]}"; do
    timeout 15s "$test_executable" "$name"
    passed=$((passed + 1))
done
printf 'Passed %s/%s tests\n' "$passed" "${#cases[@]}"
