
#include "SignalFd.hpp"
#include <cerrno>
#include <cstdio>
#include <signal.h>
#include <sys/signalfd.h>
#include <system_error>

SignalFd::SignalFd() {
	sigset_t mask{};
	sigemptyset(&mask);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);

	int rc = pthread_sigmask(SIG_BLOCK, &mask, &old_mask_);
	if (rc != 0) {
		throw std::system_error(rc, std::generic_category(), "pthread_sigmask add");
	}

	signal_fd_.reset(signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC));
	if (!signal_fd_) {
		const int saved_errno = errno;
		RestoreMask();
		errno = saved_errno;
		throw std::system_error(saved_errno, std::generic_category(), "signalfd");
	}
}

SignalFd::~SignalFd() noexcept {
	const int saved_errno = errno;
	signal_fd_.reset();
	RestoreMask();
	errno = saved_errno;
}

int SignalFd::GetSignalFd() const noexcept { return signal_fd_.get(); }

void SignalFd::RestoreMask() noexcept {
	int rc = pthread_sigmask(SIG_SETMASK, &old_mask_, nullptr);
	if (rc != 0) {
		std::fprintf(stderr, "Error to restore the thread's mask: %d\n", rc);
	}
}
