#pragma once
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <stdexcept>
#include <system_error>
#include <unistd.h>
#include <cstdint>
namespace fi {
inline std::mutex mutex;
inline std::condition_variable cv;
inline int create_count = 0, fail_create_at = 0;
inline bool gate_enabled = false, fail_computation = false;
inline std::set<uint64_t> entered, released;
inline unsigned caught = 0;
inline bool submitted = false, waiting = false;
inline bool fallback_mode() {
    const char* value = std::getenv("SOCKET_FAULT_MODE");
    return value && (std::strcmp(value, "worker_fallback") == 0 || std::strcmp(value, "notify_failure") == 0);
}
inline void after_submit() {
    if (!fallback_mode()) return;
    std::lock_guard<std::mutex> lock(mutex);
    submitted = true;
}
inline void before_wait() {
    if (!fallback_mode()) return;
    std::lock_guard<std::mutex> lock(mutex);
    if (submitted) { waiting = true; cv.notify_all(); }
}
inline bool mode(const char* name) {
    const char* value = std::getenv("SOCKET_FAULT_MODE");
    return value && std::strcmp(value, name) == 0;
}
inline void before_create() {
    if (++create_count == fail_create_at)
        throw std::system_error(EAGAIN, std::generic_category(), "FI create worker");
}
inline void before_compute(uint64_t id) {
    if (fallback_mode()) {
        std::unique_lock<std::mutex> lock(mutex);
        if (!cv.wait_for(lock, std::chrono::seconds(4), []{return waiting;}))
            throw std::runtime_error("FI fallback gate timeout");
    }
    if (mode("worker_std") || mode("worker_fallback"))
        throw std::runtime_error("FI worker computation");
    if (mode("worker_unknown")) throw 42;
    if (!gate_enabled || id > 102) return;
    std::unique_lock<std::mutex> lock(mutex);
    entered.insert(id);
    cv.notify_all();
    if (!cv.wait_for(lock, std::chrono::seconds(4), [&]{return released.count(id) != 0;}))
        throw std::runtime_error("FI gate timeout");
    if (fail_computation) throw std::runtime_error(id == 101 ? "FI first" : "FI second");
}
inline void after_catch() {
    std::lock_guard<std::mutex> lock(mutex);
    ++caught;
    cv.notify_all();
}
inline ssize_t write_notification(int fd, const void* data, size_t size) noexcept {
    if (mode("notify_failure") || mode("worker_fallback")) {
        errno = EIO;
        return -1;
    }
    return ::write(fd, data, size);
}
}
