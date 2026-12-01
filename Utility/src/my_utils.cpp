#include <chrono>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <ostream>
#include <string>
#include <sys/epoll.h>
#include <unistd.h>

std::mutex cout_mutex;

std::string GetTimestamp() {
	using namespace std::chrono;

	auto now = system_clock::now();
	auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;

	std::time_t time = system_clock::to_time_t(now);
	std::tm tm{};
	localtime_r(&time, &tm); // macOS / Linux

	std::ostringstream oss;
	oss << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") << '.' << std::setfill('0') << std::setw(3) << ms.count();
	return oss.str();
}

void Log(const std::string& message, int error = -1) {
	std::lock_guard<std::mutex> lock(cout_mutex);

	std::cout << "[" << GetTimestamp() << "] " << message;

	if (error != -1) {
		std::error_code ec(error, std::generic_category());
		std::cout << ": " << ec.message() << " (errno=" << error << ")";
	}

	std::cout << '\n';
}

int GetRemainingTimeout(const std::chrono::steady_clock::time_point& deadline) {
	auto remaining = deadline - std::chrono::steady_clock::now();
	if (remaining <= std::chrono::milliseconds(0)) {
		return 0;
	}

	auto remaining_ms_rounded = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
	if (std::numeric_limits<int>::max() < remaining_ms_rounded) {
		remaining_ms_rounded = std::numeric_limits<int>::max();
	}
	int remaining_ms = static_cast<int>(remaining_ms_rounded);

	return remaining_ms;
}

int set_nonblocking(int fd) {
	int flags = fcntl(fd, F_GETFL, 0);
	return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

// Вспомогательная функция для регистрации сокета в epoll
bool register_socket(int epoll_fd, int fd, uint32_t events) {
	set_nonblocking(fd);
	epoll_event ev{};
	ev.events = events; // Устанавливаем флаги (например, EPOLLIN)
	ev.data.fd = fd;    // Сохраняем дескриптор сокета в структуру события

	if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &ev) < 0) {
		const int saved_errno = errno;
		Log("epoll_ctl", saved_errno);
		return false;
	}
	return true;
}

