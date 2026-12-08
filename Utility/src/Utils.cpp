#include "Utils.hpp"
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <iostream>
#include <mutex>
#include <string>
#include <system_error>

namespace {
constexpr int TIMESTAMP_BUFFER_SIZE = 32;

class ErrnoGuard {
private:
	int saved_errno_;

public:
	ErrnoGuard() noexcept { saved_errno_ = errno; };
	~ErrnoGuard() noexcept { errno = saved_errno_; }

	ErrnoGuard(const ErrnoGuard&) = delete;
	ErrnoGuard& operator=(const ErrnoGuard&) = delete;

	ErrnoGuard(ErrnoGuard&&) = delete;
	ErrnoGuard& operator=(ErrnoGuard&&) = delete;
};

std::mutex cout_mutex;
bool MakeTimestamp(char (&buffer)[TIMESTAMP_BUFFER_SIZE]) noexcept {
	const auto now = std::chrono::system_clock::now();
	const auto time = std::chrono::system_clock::to_time_t(now);

	std::tm tm{};
	if (::localtime_r(&time, &tm) == nullptr) {
		return false;
	}

	const auto len = std::strftime(buffer, sizeof(buffer), "[%Y-%m-%d %H:%M:%S", &tm);

	if (len == 0) {
		return false;
	}

	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;

	const int written = std::snprintf(buffer + len, sizeof(buffer) - len, ".%03lld]", static_cast<long long>(ms));

	return written >= 0 && static_cast<std::size_t>(written) < sizeof(buffer) - len;
}
} // namespace

void Log(const std::string& message, int error) {
	ErrnoGuard errno_guard;

	char timestamp[TIMESTAMP_BUFFER_SIZE];
	std::lock_guard<std::mutex> lock(cout_mutex);
	if (MakeTimestamp(timestamp)) {
		std::cout << timestamp << " " << message;
	} else {
		std::cout << message;
	}

	if (error != -1) {
		std::error_code ec(error, std::generic_category());
		std::cout << ": " << ec.message() << " (errno=" << error << ")";
	}

	std::cout << '\n';
}

void LogFatal(const char* message) noexcept {
	ErrnoGuard errno_guard;
	char timestamp[TIMESTAMP_BUFFER_SIZE];
	if (MakeTimestamp(timestamp)) {
		std::fprintf(stderr, "%s Fatal error: %s\n", timestamp, message);
	} else {
		std::fprintf(stderr, "Fatal error: %s\n", message);
	}
}
