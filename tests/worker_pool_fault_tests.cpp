#include "WorkerPool.hpp"
#include "fault_hooks.hpp"
#include <filesystem>
#include <iostream>
#include <poll.h>
#include <string>
#include <thread>
#include <sys/syscall.h>
#include <unistd.h>
using namespace std::chrono_literals;
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
size_t count_entries(const char* path) {
    size_t result = 0;
    for (const auto& entry : std::filesystem::directory_iterator(path)) {
        (void)entry; ++result;
    }
    return result;
}
void check_cleanup(size_t fds, size_t threads) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (count_entries("/proc/self/task") != threads && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(10ms);
    check(count_entries("/proc/self/task") == threads, "worker thread leak");
    check(count_entries("/proc/self/fd") == fds, "file descriptor leak");
}
void wait_entered(uint64_t id) {
    std::unique_lock<std::mutex> lock(fi::mutex);
    check(fi::cv.wait_for(lock, 2s, [&]{return fi::entered.count(id) != 0;}), "worker did not enter compute gate");
}
void release(uint64_t id) {
    std::lock_guard<std::mutex> lock(fi::mutex);
    fi::released.insert(id);
    fi::cv.notify_all();
}
void wait_caught(unsigned n) {
    std::unique_lock<std::mutex> lock(fi::mutex);
    check(fi::cv.wait_for(lock, 2s, [&]{return fi::caught >= n;}), "worker did not finish catch");
}
void expect_worker_error(WorkerPool& pool, const char* msg) {
    try { pool.RethrowWorkerError(); }
    catch (const std::runtime_error& ex) { check(std::string(ex.what()) == msg, "wrong saved error"); return; }
    throw std::runtime_error("missing saved worker exception");
}
void test_zero() {
    // Цель: нулевое число потоков отвергается классом без утечки FD.
    try { WorkerPool pool(0); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("zero workers accepted");
}
void test_create_failure(int n) {
    // Цель: при имитации отказа перед созданием первого или третьего потока выполняется откат.
    fi::fail_create_at = n;
    try { WorkerPool pool(4); }
    catch (const std::system_error& ex) {
        check(ex.code().value() == EAGAIN && fi::create_count == n, "wrong constructor error");
        return;
    }
    throw std::runtime_error("constructor accepted injected failure");
}
void test_first_error() {
    // Цель: два потока выбрасывают исключения; сохраняется первое зафиксированное исключение.
    fi::gate_enabled = true; fi::fail_computation = true;
    WorkerPool pool(2);
    pool.Submit(Task{101, 2, 3, 0});
    pool.Submit(Task{102, 2, 3, 0});
    wait_entered(101); wait_entered(102);
    release(101); wait_caught(1);
    expect_worker_error(pool, "FI first");
    release(102); wait_caught(2);
    expect_worker_error(pool, "FI first");
    bool rejected = false;
    try { pool.Submit(Task{103, 2, 3, 0}); }
    catch (const std::runtime_error& ex) { rejected = std::string(ex.what()) == "FI first"; }
    check(rejected, "Submit did not propagate first error");
    check(pool.TakeResults().empty(), "unexpected result after worker failure");
}
void test_cancel_compute() {
    // Цель: отмена точно вне мьютекса во время вычисления не уничтожает рабочий поток.
    fi::gate_enabled = true;
    WorkerPool pool(1);
    pool.Submit(Task{101, 2, 3, 0});
    wait_entered(101);
    check(pool.Cancel(101), "active computation not cancellable");
    check(pool.Submit(Task{103, 7, 8, 0}) == 1, "worker not counted as busy");
    release(101);
    pollfd pfd{pool.GetEventFd(), POLLIN, 0};
    check(::poll(&pfd, 1, 2000) == 1 && (pfd.revents & POLLIN), "next task did not notify");
    uint64_t value = 0;
    check(::read(pool.GetEventFd(), &value, sizeof(value)) == static_cast<ssize_t>(sizeof(value)), "eventfd read failed");
    auto results = pool.TakeResults();
    check(results.size() == 1, "unexpected number of results");
    check(results.front().connection_id == 103 && results.front().result == 56, "cancelled task published or next result wrong");
    pool.RethrowWorkerError();
}
int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected case name");
        // TSan может создать служебный поток при первом pthread_create.
        // Инициализируем runtime до измерения; рабочие потоки пула ещё не созданы.
        long warmup_tid = -1;
        std::thread warmup([&] { warmup_tid = ::syscall(SYS_gettid); });
        warmup.join();
        const auto warmup_path = std::filesystem::path("/proc/self/task") / std::to_string(warmup_tid);
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (std::filesystem::exists(warmup_path) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(10ms);
        check(!std::filesystem::exists(warmup_path), "warmup thread did not exit");
        auto fds = count_entries("/proc/self/fd"), threads = count_entries("/proc/self/task");
        std::string name = argv[1];
        if (name == "zero") test_zero();
        else if (name == "create_first") test_create_failure(1);
        else if (name == "create_third") test_create_failure(3);
        else if (name == "first_error") test_first_error();
        else if (name == "cancel_compute") test_cancel_compute();
        else throw std::runtime_error("unknown case");
        check_cleanup(fds, threads);
        return 0;
    } catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; return 1; }
}
