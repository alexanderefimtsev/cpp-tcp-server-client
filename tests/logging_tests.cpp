#include "Utils.hpp"

#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <iostream>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#include <unistd.h>

namespace {
enum class Fault { None, Localtime, Strftime, Snprintf, Truncation };
thread_local Fault fault = Fault::None;
thread_local int fault_hits = 0;
thread_local bool disturb_errno = false;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Capture {
    int fd_;
    int saved_ = -1;
    FILE* file_ = nullptr;
public:
    explicit Capture(int fd) : fd_(fd) {
        std::cout.flush();
        std::fflush(nullptr);
        file_ = std::tmpfile();
        if (!file_) throw std::runtime_error("tmpfile failed");
        saved_ = ::dup(fd_);
        if (saved_ < 0 || ::dup2(::fileno(file_), fd_) < 0) {
            if (saved_ >= 0) ::close(saved_);
            std::fclose(file_);
            throw std::runtime_error("redirect failed");
        }
    }
    ~Capture() {
        std::cout.flush();
        std::fflush(nullptr);
        ::dup2(saved_, fd_);
        ::close(saved_);
        std::fclose(file_);
    }
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;
    std::string Read() {
        std::cout.flush();
        Check(std::fflush(nullptr) == 0, "flush failed");
        Check(std::fseek(file_, 0, SEEK_SET) == 0, "seek failed");
        std::string result;
        char buffer[4096];
        std::size_t n;
        while ((n = std::fread(buffer, 1, sizeof(buffer), file_)) != 0)
            result.append(buffer, n);
        Check(!std::ferror(file_), "read failed");
        return result;
    }
};

const std::regex timestamp_pattern(
    R"(^\[([0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2})\.([0-9]{3})\] (.*)$)");

std::string Payload(const std::string& line) {
    std::smatch match;
    Check(std::regex_match(line, match, timestamp_pattern), "invalid timestamp format");
    return match[3].str();
}

std::string SingleLine(const std::string& text) {
    Check(!text.empty() && text.back() == '\n', "missing newline");
    Check(text.find('\n') == text.size() - 1, "expected exactly one line");
    return text.substr(0, text.size() - 1);
}

// Проверяем формат временной метки и соответствие текущему времени UTC.
void NormalFormat() {
    Capture out(STDOUT_FILENO), err(STDERR_FILENO);
    auto before = std::chrono::system_clock::now();
    Log("normal message");
    auto after = std::chrono::system_clock::now();
    auto line = SingleLine(out.Read());
    Check(Payload(line) == "normal message", "incorrect message");
    std::smatch match;
    Check(std::regex_match(line, match, timestamp_pattern), "invalid timestamp");
    std::tm tm{};
    auto date = match[1].str();
    auto* end = ::strptime(date.c_str(), "%Y-%m-%d %H:%M:%S", &tm);
    Check(end && *end == '\0', "invalid timestamp date");
    auto stamp = std::chrono::system_clock::from_time_t(::timegm(&tm)) +
        std::chrono::milliseconds(std::stoi(match[2].str()));
    Check(stamp >= before - std::chrono::milliseconds(1) && stamp <= after,
          "timestamp outside call interval");
    Check(err.Read().empty(), "Log wrote to stderr");
}

// Проверяем текст системной ошибки и точный номер errno.
void ErrorSuffix() {
    Capture out(STDOUT_FILENO), err(STDERR_FILENO);
    Log("operation failed", EPIPE);
    Check(Payload(SingleLine(out.Read())) == "operation failed: Broken pipe (errno=" +
          std::to_string(EPIPE) + ")", "incorrect error suffix");
    Check(err.Read().empty(), "Log wrote to stderr");
}

// Проверяем, что LogFatal пишет только в stderr с корректным префиксом.
void FatalStderr() {
    static_assert(noexcept(LogFatal("fatal")));
    Capture out(STDOUT_FILENO), err(STDERR_FILENO);
    LogFatal("fatal message");
    Check(Payload(SingleLine(err.Read())) == "Fatal error: fatal message", "incorrect fatal message");
    Check(out.Read().empty(), "LogFatal wrote to stdout");
}

// Проверяем сохранение errno даже при его изменении внутри localtime_r.
void ErrnoPreserved() {
    Capture out(STDOUT_FILENO), err(STDERR_FILENO);
    const std::string message = "errno check";
    disturb_errno = true;
    errno = EBUSY;
    Log(message);
    const int normal = errno;
    errno = ENOSPC;
    Log(message, EPIPE);
    const int with_error = errno;
    errno = EDOM;
    LogFatal("errno check");
    const int fatal = errno;
    disturb_errno = false;
    Check(normal == EBUSY && with_error == ENOSPC && fatal == EDOM,
          "errno changed during logging");
}

class ThrowingBuffer : public std::streambuf {
    std::streamsize xsputn(const char*, std::streamsize) override {
        errno = EIO;
        throw std::runtime_error("injected output failure");
    }
    int_type overflow(int_type) override {
        errno = EIO;
        throw std::runtime_error("injected output failure");
    }
};

// Проверяем восстановление errno при исключении и освобождение мьютекса Log.
void ErrnoOnException() {
    ThrowingBuffer buffer;
    auto* original = std::cout.rdbuf(&buffer);
    auto exceptions = std::cout.exceptions();
    std::cout.exceptions(std::ios::badbit | std::ios::failbit);
    const std::string message = "throw";
    bool caught = false;
    errno = ENOSPC;
    try { Log(message); }
    catch (...) { caught = true; }
    const int after = errno;
    std::cout.exceptions(std::ios::goodbit);
    std::cout.rdbuf(original);
    std::cout.clear();
    std::cout.exceptions(exceptions);
    Check(caught, "output exception did not propagate");
    Check(after == ENOSPC, "errno not restored after exception");
    Capture out(STDOUT_FILENO);
    Log("after exception");
    Check(Payload(SingleLine(out.Read())) == "after exception", "logging did not recover");
}

void Fallback(Fault kind) {
    Capture out(STDOUT_FILENO), err(STDERR_FILENO);
    const std::string message = "fallback";
    fault = kind;
    fault_hits = 0;
    errno = ENOSPC;
    Log(message, EPIPE);
    int after_log = errno;
    errno = EBUSY;
    LogFatal("fallback");
    int after_fatal = errno;
    fault = Fault::None;
    Check(fault_hits == 2, "injection did not reach both functions");
    Check(after_log == ENOSPC && after_fatal == EBUSY, "fallback changed errno");
    Check(out.Read() == "fallback: Broken pipe (errno=" + std::to_string(EPIPE) + ")\n",
          "incorrect normal fallback");
    Check(err.Read() == "Fatal error: fallback\n", "incorrect fatal fallback");
}

// Проверяем резервный вывод при отказе localtime_r.
void FallbackLocaltime() { Fallback(Fault::Localtime); }
// Проверяем резервный вывод при нулевом результате strftime.
void FallbackStrftime() { Fallback(Fault::Strftime); }
// Проверяем резервный вывод при отрицательном результате snprintf.
void FallbackSnprintf() { Fallback(Fault::Snprintf); }
// Проверяем резервный вывод при усечении строки snprintf.
void FallbackTruncation() { Fallback(Fault::Truncation); }

void CheckLines(const std::string& text, std::set<std::string> expected) {
    Check(!text.empty() && text.back() == '\n', "missing final newline");
    std::istringstream input(text);
    std::string line;
    while (std::getline(input, line)) {
        auto payload = Payload(line);
        Check(expected.erase(payload) == 1, "unexpected, interleaved or duplicate log line");
    }
    Check(expected.empty(), "missing log lines");
}

// Проверяем отсутствие потерянных, дублированных и перемешанных строк в обоих потоках вывода.
void ConcurrentLogging() {
    Capture out(STDOUT_FILENO), err(STDERR_FILENO);
    constexpr int threads = 8, messages = 100;
    std::set<std::string> normal, fatal;
    for (int i = 0; i < threads; ++i)
        for (int j = 0; j < messages; ++j) {
            auto id = std::to_string(i) + ":" + std::to_string(j);
            normal.insert("normal " + id);
            fatal.insert("Fatal error: fatal " + id);
        }
    std::vector<std::thread> workers;
    for (int i = 0; i < threads; ++i)
        workers.emplace_back([i] {
            for (int j = 0; j < messages; ++j) {
                auto id = std::to_string(i) + ":" + std::to_string(j);
                Log("normal " + id);
                LogFatal(("fatal " + id).c_str());
            }
        });
    for (auto& worker : workers) worker.join();
    CheckLines(out.Read(), normal);
    CheckLines(err.Read(), fatal);
}
} // namespace

extern "C" std::tm* __real_localtime_r(const std::time_t*, std::tm*);
extern "C" std::tm* __wrap_localtime_r(const std::time_t* time, std::tm* result) {
    if (fault == Fault::Localtime) { ++fault_hits; errno = EOVERFLOW; return nullptr; }
    auto* value = __real_localtime_r(time, result);
    if (disturb_errno) errno = EIO;
    return value;
}
extern "C" std::size_t __real_strftime(char*, std::size_t, const char*, const std::tm*);
extern "C" std::size_t __wrap_strftime(char* out, std::size_t size, const char* fmt, const std::tm* tm) {
    if (fault == Fault::Strftime) { ++fault_hits; errno = EIO; return 0; }
    return __real_strftime(out, size, fmt, tm);
}
extern "C" int __wrap_snprintf(char* out, std::size_t size, const char* fmt, ...) {
    if (fault == Fault::Snprintf || fault == Fault::Truncation) {
        ++fault_hits;
        errno = EIO;
        if (size) out[0] = '\0';
        return fault == Fault::Snprintf ? -1 : static_cast<int>(size);
    }
    va_list args;
    va_start(args, fmt);
    int result = std::vsnprintf(out, size, fmt, args);
    va_end(args);
    return result;
}

#if defined(__GLIBC__)
// В оптимизированной сборке с _FORTIFY_SOURCE glibc может заменить snprintf
// на __snprintf_chk. Перехватываем и этот вызов, сохраняя проверку границ
// реальной функции при отключённой инъекции.
extern "C" int __vsnprintf_chk(char*, std::size_t, int, std::size_t, const char*, va_list) noexcept;
extern "C" int __wrap___snprintf_chk(char* out, std::size_t size, int flag,
                                   std::size_t object_size, const char* fmt, ...) {
    if (fault == Fault::Snprintf || fault == Fault::Truncation) {
        ++fault_hits;
        errno = EIO;
        if (size) out[0] = '\0';
        return fault == Fault::Snprintf ? -1 : static_cast<int>(size);
    }
    va_list args;
    va_start(args, fmt);
    int result = __vsnprintf_chk(out, size, flag, object_size, fmt, args);
    va_end(args);
    return result;
}
#endif

int main(int argc, char** argv) {
    const struct { const char* name; void (*test)(); } cases[] = {
        {"normal_format", NormalFormat}, {"error_suffix", ErrorSuffix},
        {"fatal_stderr", FatalStderr}, {"errno_preserved", ErrnoPreserved},
        {"errno_on_exception", ErrnoOnException}, {"fallback_localtime", FallbackLocaltime},
        {"fallback_strftime", FallbackStrftime}, {"fallback_snprintf", FallbackSnprintf},
        {"fallback_truncation", FallbackTruncation}, {"concurrent_logging", ConcurrentLogging}
    };
    if (argc != 2) return 2;
    for (const auto& test : cases) {
        if (std::string(argv[1]) != test.name) continue;
        try { test.test(); std::cout << "OK   " << test.name << '\n'; return 0; }
        catch (const std::exception& e) { std::cerr << "FAIL " << test.name << ": " << e.what() << '\n'; return 1; }
    }
    return 2;
}
