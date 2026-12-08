
#!/usr/bin/env bash

set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

run_check() {
    local mode="$1"
    local report_dir
    local result=0
    local process_status=0

    report_dir=$(mktemp -d "/tmp/socket-${mode}.XXXXXX") || return 1

    echo "========================================"
    echo "Running: $mode"
    echo "Reports: $report_dir"
    echo "========================================"

    case "$mode" in
        asan-ubsan)
            cmake -S . -B "build/$mode" \
                -DBUILD_TESTING=ON \
                -DCMAKE_BUILD_TYPE=Debug \
                -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
                -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined -static-libasan" || return 1
            ;;

        tsan)
            cmake -S . -B "build/$mode" \
                -DBUILD_TESTING=ON \
                -DCMAKE_BUILD_TYPE=Debug \
                -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer" \
                -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" || return 1
            ;;

        *)
            echo "Unknown mode: $mode"
            return 1
            ;;
    esac

    cmake --build "build/$mode" -j || return 1

    case "$mode" in
        asan-ubsan)
            ASAN_OPTIONS="detect_leaks=1:halt_on_error=1:log_path=$report_dir/asan" \
            UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1:log_path=$report_dir/ubsan" \
            ctest --test-dir "build/$mode" \
                -V --no-tests=error || result=$?
            ;;

        tsan)
            TSAN_OPTIONS="halt_on_error=1:exitcode=66:detect_deadlocks=1:log_path=$report_dir/tsan" \
            ctest --test-dir "build/$mode" \
                -V --no-tests=error || result=$?
            ;;
    esac

    echo "CTest exit code: $result"

    if [[ -n "$(find "$report_dir" -type f -print -quit)" ]]; then
        echo "ERROR: Sanitizer reports found"
        find "$report_dir" -type f -print -exec cat {} \;
        result=1
    else
        echo "OK: No sanitizer reports"
    fi

    pgrep -a -x socket_epoll || process_status=$?

    case "$process_status" in
        0)
            echo "ERROR: Server processes remain"
            result=1
            ;;
        1)
            echo "OK: No remaining server processes"
            ;;
        *)
            echo "ERROR: Process check failed"
            result=1
            ;;
    esac

    if [[ "$result" -eq 0 ]]; then
        echo "PASSED: $mode"
    else
        echo "FAILED: $mode"
    fi

    return "$result"
}

case "${1:-all}" in
    all)
        overall=0
        run_check asan-ubsan || overall=1
        run_check tsan || overall=1
        if (( overall != 0 )); then exit 1; fi
        ;;
    asan-ubsan|tsan)
        run_check "$1"
        ;;
    *)
        echo "Usage: $0 [all|asan-ubsan|tsan]"
        exit 1
        ;;
esac

echo "All requested checks passed."
