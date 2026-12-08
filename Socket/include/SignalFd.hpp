#pragma once

#include "UniqueFd.hpp"
#include <signal.h> // IWYU pragma: keep

class SignalFd {
private:
	UniqueFd signal_fd_;
	sigset_t old_mask_{};
	void RestoreMask() noexcept;

public:
	SignalFd();
	~SignalFd() noexcept;

	SignalFd(const SignalFd&) = delete;
	SignalFd& operator=(const SignalFd&) = delete;
	SignalFd(SignalFd&&) = delete;
	SignalFd& operator=(SignalFd&&) = delete;

	int GetSignalFd() const noexcept;
};