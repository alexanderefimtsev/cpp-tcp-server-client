#include "SignalFd.hpp"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdexcept>
#include <system_error>
#include <sys/signalfd.h>
#include <type_traits>
#include <unistd.h>

static_assert(!std::is_copy_constructible_v<SignalFd>);
static_assert(!std::is_copy_assignable_v<SignalFd>);
static_assert(!std::is_move_constructible_v<SignalFd>);
static_assert(!std::is_move_assignable_v<SignalFd>);
static_assert(std::is_nothrow_destructible_v<SignalFd>);

namespace {
bool fail_signalfd = false;
bool fail_sigmask = false;
bool clobber_restore_errno = false;
int signalfd_calls = 0;
int sigmask_calls = 0;
int injected_fd = -1;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

sigset_t CurrentMask() {
    sigset_t mask{};
    Check(pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0, "read signal mask");
    return mask;
}

void SetMask(const sigset_t& mask) {
    Check(pthread_sigmask(SIG_SETMASK, &mask, nullptr) == 0, "set signal mask");
}

bool EqualMasks(const sigset_t& a, const sigset_t& b) {
    for (int n = 1; n < NSIG; ++n) {
        if (sigismember(&a, n) != sigismember(&b, n)) return false;
    }
    return true;
}

sigset_t InitialMask(bool block_int = true) {
    sigset_t mask{};
    Check(sigemptyset(&mask) == 0, "sigemptyset");
    Check(sigaddset(&mask, SIGUSR1) == 0, "sigaddset SIGUSR1");
    if (block_int) Check(sigaddset(&mask, SIGINT) == 0, "sigaddset SIGINT");
    SetMask(mask);
    return CurrentMask();
}

void CheckBlocked(const sigset_t& initial) {
    auto expected = initial;
    sigaddset(&expected, SIGINT);
    sigaddset(&expected, SIGTERM);
    Check(EqualMasks(expected, CurrentMask()), "unexpected blocked signal mask");
}

void CheckClosed(int fd) {
    Check(fd >= 0, "invalid test descriptor");
    errno = 0;
    const int rc = fcntl(fd, F_GETFD);
    const int error = errno;
    Check(rc == -1 && error == EBADF, "descriptor not closed");
}

// Проверяем точное восстановление исходной маски, включая ранее блокированные сигналы.
void MaskRestore() {
    const auto initial = InitialMask();
    {
        SignalFd signal;
        CheckBlocked(initial);
    }
    Check(EqualMasks(initial, CurrentMask()), "mask was not restored");
}

// Проверяем флаги реального дескриптора и его закрытие при разрушении объекта.
void FdFlagsAndClose() {
    int fd = -1;
    {
        SignalFd signal;
        fd = signal.GetSignalFd();
        Check(fd >= 0, "invalid signalfd");
        const int status_flags = fcntl(fd, F_GETFL);
        const int fd_flags = fcntl(fd, F_GETFD);
        Check(status_flags >= 0 && (status_flags & O_NONBLOCK), "O_NONBLOCK missing");
        Check(fd_flags >= 0 && (fd_flags & FD_CLOEXEC), "FD_CLOEXEC missing");
    }
    CheckClosed(fd);
}

// Проверяем сохранение errno деструктором после закрытия FD и восстановления маски.
void ErrnoPreserved() {
    int fd = -1;
    {
        SignalFd signal;
        fd = signal.GetSignalFd();
        clobber_restore_errno = true;
        errno = EDOM;
    }
    const int error = errno;
    Check(!clobber_restore_errno, "restore hook was not reached");
    Check(error == EDOM, "destructor changed errno");
    CheckClosed(fd);
}

// Проверяем откат маски и сохранение исходного кода ошибки при отказе signalfd.
void SignalfdFailure() {
    const auto initial = InitialMask(false);
    const int calls = signalfd_calls;
    fail_signalfd = true;
    clobber_restore_errno = true;
    bool caught = false;
    try {
        SignalFd signal;
    } catch (const std::system_error& e) {
        caught = true;
        Check(e.code() == std::error_code(EMFILE, std::generic_category()), "wrong signalfd error code");
    }
    Check(caught, "signalfd failure did not throw");
    Check(!fail_signalfd && signalfd_calls == calls + 1, "signalfd injection not reached");
    Check(!clobber_restore_errno, "restore hook was not reached");
    Check(EqualMasks(initial, CurrentMask()), "mask not restored after signalfd failure");
    Check(injected_fd == -1, "unexpected signalfd allocation");
    { SignalFd signal; CheckBlocked(initial); }
    Check(EqualMasks(initial, CurrentMask()), "recovery after failure did not restore mask");
}

// Проверяем отказ pthread_sigmask: signalfd не вызывается, исходная маска не меняется.
void SigmaskFailure() {
    const auto initial = InitialMask();
    const int mask_calls = sigmask_calls;
    const int fd_calls = signalfd_calls;
    fail_sigmask = true;
    bool caught = false;
    try {
        SignalFd signal;
    } catch (const std::system_error& e) {
        caught = true;
        Check(e.code() == std::error_code(EINVAL, std::generic_category()), "wrong pthread_sigmask error code");
    }
    Check(caught, "pthread_sigmask failure did not throw");
    Check(!fail_sigmask && sigmask_calls == mask_calls + 1, "unexpected mask operations on failure");
    Check(signalfd_calls == fd_calls, "signalfd called after mask failure");
    Check(EqualMasks(initial, CurrentMask()), "mask changed on pthread_sigmask failure");
}

void ReadSignal(int fd, int signo) {
    Check(pthread_kill(pthread_self(), signo) == 0, "pthread_kill failed");
    signalfd_siginfo info{};
    ssize_t n;
    do { n = read(fd, &info, sizeof(info)); } while (n == -1 && errno == EINTR);
    Check(n == static_cast<ssize_t>(sizeof(info)), "signal read failed");
    Check(info.ssi_signo == static_cast<unsigned>(signo), "wrong signal received");
}

// Проверяем чтение реальных сигналов и повторное получение после чтения предыдущего.
void SignalDelivery() {
    const auto initial = InitialMask(false);
    {
        SignalFd signal;
        const int fd = signal.GetSignalFd();
        ReadSignal(fd, SIGINT);
        ReadSignal(fd, SIGTERM);
        ReadSignal(fd, SIGTERM);
        signalfd_siginfo info{};
        errno = 0;
        const auto n = read(fd, &info, sizeof(info));
        const int error = errno;
        Check(n == -1 && (error == EAGAIN || error == EWOULDBLOCK), "signalfd should be empty");
    }
    Check(EqualMasks(initial, CurrentMask()), "mask not restored after signal delivery");
}

// Проверяем закрытие FD и восстановление маски при исключении в пользовательском коде.
void ExceptionUnwind() {
    const auto initial = InitialMask(false);
    int fd = -1;
    struct TestException {};
    bool caught = false;
    try {
        SignalFd signal;
        fd = signal.GetSignalFd();
        CheckBlocked(initial);
        throw TestException{};
    } catch (const TestException&) { caught = true; }
    Check(caught, "test exception not caught");
    CheckClosed(fd);
    Check(EqualMasks(initial, CurrentMask()), "mask not restored during unwind");
}

// Проверяем вложенные объекты: внутренний восстанавливает маску внешнего, внешний — исходную.
void NestedScopes() {
    const auto initial = InitialMask(false);
    int outer_fd = -1;
    {
        SignalFd outer;
        outer_fd = outer.GetSignalFd();
        const auto outer_mask = CurrentMask();
        CheckBlocked(initial);
        int inner_fd = -1;
        {
            SignalFd inner;
            inner_fd = inner.GetSignalFd();
            Check(inner_fd != outer_fd, "descriptors are not distinct");
            Check(EqualMasks(outer_mask, CurrentMask()), "nested mask changed");
        }
        CheckClosed(inner_fd);
        Check(fcntl(outer_fd, F_GETFD) >= 0, "outer descriptor closed prematurely");
        Check(EqualMasks(outer_mask, CurrentMask()), "inner destructor restored wrong mask");
    }
    CheckClosed(outer_fd);
    Check(EqualMasks(initial, CurrentMask()), "outer destructor restored wrong mask");
}
} // namespace

extern "C" int __real_signalfd(int, const sigset_t*, int);
extern "C" int __wrap_signalfd(int fd, const sigset_t* mask, int flags) {
    ++signalfd_calls;
    if (fail_signalfd) {
        fail_signalfd = false;
        errno = EMFILE;
        return -1;
    }
    injected_fd = __real_signalfd(fd, mask, flags);
    return injected_fd;
}

extern "C" int __real_pthread_sigmask(int, const sigset_t*, sigset_t*);
extern "C" int __wrap_pthread_sigmask(int how, const sigset_t* set, sigset_t* old) {
    ++sigmask_calls;
    if (fail_sigmask) {
        fail_sigmask = false;
        return EINVAL;
    }
    const int rc = __real_pthread_sigmask(how, set, old);
    if (clobber_restore_errno && how == SIG_SETMASK && set != nullptr) {
        clobber_restore_errno = false;
        errno = EIO;
    }
    return rc;
}

int main(int argc, char** argv) {
    const struct { const char* name; void (*run)(); } tests[] = {
        {"mask_restore", MaskRestore}, {"fd_flags_and_close", FdFlagsAndClose},
        {"errno_preserved", ErrnoPreserved}, {"signalfd_failure", SignalfdFailure},
        {"sigmask_failure", SigmaskFailure}, {"signal_delivery", SignalDelivery},
        {"exception_unwind", ExceptionUnwind}, {"nested_scopes", NestedScopes}
    };
    if (argc != 2) { std::fprintf(stderr, "Specify one test name\n"); return 2; }
    for (const auto& test : tests) {
        if (std::strcmp(argv[1], test.name) != 0) continue;
        try {
            test.run();
            std::printf("OK   %s\n", test.name);
            return 0;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "FAIL %s: %s\n", test.name, e.what());
            return 1;
        }
    }
    std::fprintf(stderr, "Unknown test: %s\n", argv[1]);
    return 2;
}
