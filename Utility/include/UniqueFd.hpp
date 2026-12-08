#pragma once

#include <cerrno>
#include <unistd.h>

class UniqueFd {
private:
	int fd_ = -1;

public:
	UniqueFd() noexcept = default;
	explicit UniqueFd(int fd) noexcept
	    : fd_(fd) {}

	~UniqueFd() noexcept { reset(); }

	UniqueFd(UniqueFd&& other) noexcept
	    : fd_(other.release()) {}

	UniqueFd& operator=(UniqueFd&& other) noexcept {
		if (this != &other) {
			reset(other.release());
		}
		return *this;
	}

	UniqueFd(const UniqueFd& other) = delete;
	UniqueFd& operator=(const UniqueFd& other) = delete;

	int get() const noexcept { return fd_; }

	int release() noexcept {
		int fd = fd_;
		fd_ = -1;
		return fd;
	}

	void reset(int fd = -1) noexcept {

		if (fd == fd_)
			return;

		if (fd_ >= 0) {
			int saved_errno = errno;
			::close(fd_);
			errno = saved_errno;
		}
		fd_ = fd;
	}
	explicit operator bool() const noexcept { return fd_ >= 0; }
};
