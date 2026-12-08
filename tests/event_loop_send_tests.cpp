#include "ConnectionManager.hpp"
#include "EventLoop.hpp"
#include "EpollPoller.hpp"
#include "IEventPoller.hpp"
#include "ServerConstants.hpp"
#include "UniqueFd.hpp"
#include "WorkerPool.hpp"
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <poll.h>
#include <pthread.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct SendStep {
    std::string_view expected;
    int count; // -1: EAGAIN; -2: реальный EPIPE; положительное число: отправка указанного числа байтов.
};
std::vector<SendStep> send_steps;
std::size_t send_index = 0;
bool send_mismatch = false;
int target_fd = -1;
struct CtlFault {
    int fd = -1;
    int op = -1;
    uint32_t events = 0;
    bool armed = false;
    int hits = 0;
} ctl_fault;
void ArmCtlFault(int fd, int op, uint32_t events = 0) {
    Check(!ctl_fault.armed, "previous epoll_ctl fault not consumed");
    ctl_fault = {fd, op, events, true, 0};
}
void VerifyCtlFault() {
    Check(!ctl_fault.armed && ctl_fault.hits == 1, "expected epoll_ctl fault not injected exactly once");
}

}

extern "C" int __real_epoll_ctl(int, int, int, struct epoll_event*);
extern "C" int __wrap_epoll_ctl(int epfd, int op, int fd, struct epoll_event* event) {
    if (ctl_fault.armed && fd == ctl_fault.fd && op == ctl_fault.op) {
        if ((op == EPOLL_CTL_DEL && event != nullptr) ||
            (op != EPOLL_CTL_DEL && (!event || event->events != ctl_fault.events))) {
            return __real_epoll_ctl(epfd, op, fd, event);
        }
        ctl_fault.armed = false;
        ++ctl_fault.hits;
        errno = EIO;
        return -1;
    }
    return __real_epoll_ctl(epfd, op, fd, event);
}

extern "C" ssize_t __real_send(int, const void*, size_t, int);
extern "C" ssize_t __wrap_send(int fd, const void* data, size_t size, int flags) {
    if (fd != target_fd || send_index >= send_steps.size()) {
        send_mismatch = true;
        errno = EIO;
        return -1;
    }
    const auto step = send_steps[send_index++];
    if (std::string_view(static_cast<const char*>(data), size) != step.expected) {
        send_mismatch = true;
        errno = EIO;
        return -1;
    }
    if (step.count == -1) {
        errno = EAGAIN;
        return -1;
    }
    if (step.count == -2) {
        // Не подменяем ошибку: ядро возвращает EPIPE на сокете с закрытым чтением peer.
        const auto rc = __real_send(fd, data, size, flags);
        const int saved_errno = errno;
        if (rc != -1 || saved_errno != EPIPE || !(flags & MSG_NOSIGNAL)) send_mismatch = true;
        errno = saved_errno;
        return rc;
    }
    if (step.count <= 0 || static_cast<size_t>(step.count) > size) {
        send_mismatch = true;
        errno = EIO;
        return -1;
    }
    const auto rc = __real_send(fd, data, static_cast<size_t>(step.count), flags);
    if (rc != step.count) send_mismatch = true;
    return rc;
}

namespace {
// Реальные операции epoll_ctl; порядок событий Wait задаёт тест.
class ScriptedPoller final : public IEventPoller {
    EpollPoller backend;
public:
    int client_fd = -1;
    uint64_t client_id = 0;
    uint32_t interest = 0;
    bool removed = false;
    std::size_t cursor = 0;
    std::vector<std::function<Event()>> steps;

    int Add(int fd, uint32_t events, uint64_t id) override {
        Check(client_fd == -1 || removed, "unexpected Add");
        const int rc = backend.Add(fd, events, id);
        if (rc < 0) return rc;
        removed = false;
        client_fd = fd;
        client_id = id;
        interest = events;
        return 0;
    }
    int Modify(int fd, uint32_t events, uint64_t id) override {
        Check(!removed && fd == client_fd && id == client_id, "unexpected Modify");
        const int rc = backend.Modify(fd, events, id);
        if (rc < 0) return rc;
        interest = events;
        return 0;
    }
    int Remove(int fd) override {
        if (removed || fd != client_fd) { errno = ENOENT; return -1; }
        removed = true; // Фиксируем попытку удаления; даже при DEL failure закрытие fd снимает регистрацию.
        return backend.Remove(fd);
    }
    int Wait(Event* events, int maxevents, int) override {
        Check(maxevents > 0 && cursor < steps.size(), "unexpected poller.Wait");
        events[0] = steps[cursor++]();
        return 1;
    }
};

struct Fixture {
    ScriptedPoller poller;
    WorkerPool pool{1};
    ConnectionManager connections{poller};
    UniqueFd peer;
    UniqueFd signal_read;
    UniqueFd signal_write;
    uint64_t id = 0;
    static constexpr uint64_t blocker_id = UINT64_MAX;

    explicit Fixture(bool queued) {
        AddConnection();
        int pipes[2];
        Check(::pipe2(pipes, O_NONBLOCK | O_CLOEXEC) == 0, "pipe2 failed");
        signal_read.reset(pipes[0]);
        signal_write.reset(pipes[1]);
        if (queued) Check(pool.Submit(Task{blocker_id, 1, 1, 60000}) == 0, "blocker rejected");
        SendRequest();
    }
    void AddConnection() {
        int sockets[2];
        Check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sockets) == 0, "socketpair failed");
        UniqueFd server(sockets[0]);
        peer.reset(sockets[1]);
        target_fd = server.get();
        id = connections.Add(std::move(server));
        Check(id != 0, "connection Add failed");
    }
    void SendRequest() {
        constexpr std::string_view request = "6 7 0\n";
        Check(::write(peer.get(), request.data(), request.size()) == static_cast<ssize_t>(request.size()), "request write failed");
    }
    void ClosePeerRead() {
        Check(::shutdown(peer.get(), SHUT_RD) == 0, "shutdown(SHUT_RD) failed");
    }
    void VerifyRemoval() {
        Check(connections.Find(id) == nullptr && poller.removed, "connection not removed");
        Check(::fcntl(target_fd, F_GETFD) == -1 && errno == EBADF, "descriptor not closed");
    }
    void VerifyEpipeRemoval() {
        VerifyRemoval();
        Check(!send_mismatch && send_index == 1, "expected real EPIPE with MSG_NOSIGNAL");
    }
    void VerifyCtlRemoval(std::string_view expected, std::size_t sends) {
        VerifyCtlFault();
        VerifyRemoval();
        Check(!send_mismatch && send_index == sends, "unexpected send sequence on epoll_ctl failure");
        Receive(expected, true);
    }
    void State(ConnectionState expected, uint32_t interest, std::size_t sent, std::string_view buffer) {
        const auto* conn = connections.Find(id);
        Check(conn != nullptr, "connection removed prematurely");
        Check(conn->state == expected, "wrong connection state");
        Check(conn->interest_events == interest && poller.interest == interest, "wrong event interest (EPOLLOUT registration)");
        Check(conn->bytes_sent == sent, "wrong bytes_sent");
        Check(conn->write_buffer == buffer, "wrong write buffer");
        Check(!send_mismatch, "send payload or call count mismatch");
    }
    void Receive(std::string_view expected, bool eof = false) {
        std::string received;
        char buffer[128];
        bool closed = false;
        for (;;) {
            const auto n = ::recv(peer.get(), buffer, sizeof(buffer), 0);
            if (n > 0) { received.append(buffer, static_cast<size_t>(n)); continue; }
            if (n == 0) { closed = true; break; }
            if (errno == EINTR) continue;
            Check(errno == EAGAIN || errno == EWOULDBLOCK, "peer recv failed");
            break;
        }
        Check(received == expected, "peer received incorrect bytes");
        Check(closed == eof, "unexpected peer EOF state");
    }
    Event ReadEvent() { return {id, EVENT_READ}; }
    Event WriteEvent() {
        Check(poller.interest == EVENT_WRITE, "write event without registered interest");
        return {id, EVENT_WRITE};
    }
    Event ResultEvent() {
        pollfd pfd{pool.GetEventFd(), POLLIN, 0};
        Check(::poll(&pfd, 1, 5000) == 1 && (pfd.revents & POLLIN), "worker result not ready");
        return {WORKER_POOL_ID, EVENT_READ};
    }
    void ReleaseBlocker() { Check(pool.Cancel(blocker_id), "blocker not cancelled"); }
    Event ShutdownEvent(std::string_view expected) {
        Check(connections.Find(id) == nullptr && poller.removed, "connection not removed after final write");
        Receive(expected, true);
        Check(!send_mismatch && send_index == send_steps.size(), "incomplete or unexpected send sequence");
        return SignalShutdown();
    }
    Event SignalShutdown() {
        signalfd_siginfo info{};
        info.ssi_signo = SIGTERM;
        Check(::write(signal_write.get(), &info, sizeof(info)) == static_cast<ssize_t>(sizeof(info)), "shutdown event write failed");
        return {SIGNAL_ID, EVENT_READ};
    }
    void Run() {
        EventLoop loop(-1, signal_read.get(), poller, connections, pool);
        Check(loop.Run() == 0, "EventLoop returned error");
        Check(poller.cursor == poller.steps.size(), "event sequence not completed");
    }
};

void TestResultPartial() {
    // Цель: частичный RESULT, EAGAIN, затем продолжение с правильной позиции по EVENT_WRITE.
    send_steps = {{"RESULT 42\n", 2}, {"SULT 42\n", -1}, {"SULT 42\n", 8}};
    Fixture f(false);
    f.poller.steps = {
        [&] { return f.ReadEvent(); },
        [&] { f.State(ConnectionState::WaitingResult, 0, 0, ""); return f.ResultEvent(); },
        [&] { f.State(ConnectionState::Writing, EVENT_WRITE, 2, "RESULT 42\n"); f.Receive("RE"); return f.WriteEvent(); },
        [&] { return f.ShutdownEvent("SULT 42\n"); }
    };
    f.Run();
}
void TestQueuePartial() {
    // Цель: частичный QUEUE, EAGAIN, восстановление позиции, сброс буфера и интереса до прихода RESULT.
    send_steps = {{"QUEUE 1\n", 2}, {"EUE 1\n", -1}, {"EUE 1\n", 6}, {"RESULT 42\n", 10}};
    Fixture f(true);
    f.poller.steps = {
        [&] { return f.ReadEvent(); },
        [&] { f.State(ConnectionState::WaitingResult, EVENT_WRITE, 2, "QUEUE 1\n"); f.Receive("QU"); return f.WriteEvent(); },
        [&] { f.State(ConnectionState::WaitingResult, 0, 0, ""); f.Receive("EUE 1\n"); f.ReleaseBlocker(); return f.ResultEvent(); },
        [&] { return f.ShutdownEvent("RESULT 42\n"); }
    };
    f.Run();
}
void TestQueueResultOverlap() {
    // Цель: RESULT добавляется к недоотправленному QUEUE, повторный EAGAIN сохраняет смещение и порядок сообщений.
    send_steps = {{"QUEUE 1\n", 2}, {"EUE 1\n", -1}, {"EUE 1\nRESULT 42\n", -1}, {"EUE 1\nRESULT 42\n", 16}};
    Fixture f(true);
    f.poller.steps = {
        [&] { return f.ReadEvent(); },
        [&] { f.State(ConnectionState::WaitingResult, EVENT_WRITE, 2, "QUEUE 1\n"); f.Receive("QU"); f.ReleaseBlocker(); return f.ResultEvent(); },
        [&] { f.State(ConnectionState::Writing, EVENT_WRITE, 2, "QUEUE 1\nRESULT 42\n"); f.Receive(""); return f.WriteEvent(); },
        [&] { return f.ShutdownEvent("EUE 1\nRESULT 42\n"); }
    };
    f.Run();
}

void EnableDefaultSigpipe() {
    // Тест выполняется в отдельном процессе. SIGPIPE не игнорируется и не блокируется.
    struct sigaction action{};
    action.sa_handler = SIG_DFL;
    Check(::sigemptyset(&action.sa_mask) == 0, "sigemptyset failed");
    Check(::sigaction(SIGPIPE, &action, nullptr) == 0, "sigaction(SIGPIPE) failed");
    sigset_t mask{};
    Check(::sigemptyset(&mask) == 0 && ::sigaddset(&mask, SIGPIPE) == 0, "SIGPIPE mask setup failed");
    Check(::pthread_sigmask(SIG_UNBLOCK, &mask, nullptr) == 0, "SIGPIPE unblock failed");
}
void TestResultEpipe() {
    // Цель: реальный EPIPE при отправке RESULT; соединение закрывается, тот же EventLoop обслуживает нового клиента.
    EnableDefaultSigpipe();
    send_steps = {{"RESULT 42\n", -2}, {"RESULT 42\n", 10}};
    Fixture f(false);
    f.poller.steps = {
        [&] { return f.ReadEvent(); },
        [&] { f.State(ConnectionState::WaitingResult, 0, 0, ""); f.ClosePeerRead(); return f.ResultEvent(); },
        [&] { f.VerifyEpipeRemoval(); f.AddConnection(); f.SendRequest(); return f.ReadEvent(); },
        [&] { f.State(ConnectionState::WaitingResult, 0, 0, ""); return f.ResultEvent(); },
        [&] { return f.ShutdownEvent("RESULT 42\n"); }
    };
    f.Run();
}
void TestQueueEpipe() {
    // Цель: реальный EPIPE при отправке QUEUE; ожидающая задача отменяется, дескриптор закрывается, цикл работает дальше.
    EnableDefaultSigpipe();
    send_steps = {{"QUEUE 1\n", -2}};
    Fixture f(true);
    f.poller.steps = {
        [&] { f.ClosePeerRead(); return f.ReadEvent(); },
        [&] {
            f.VerifyEpipeRemoval();
            // Блокирующая задача всё ещё занимает единственного worker: клиентская задача не могла выполниться.
            Check(!f.pool.Cancel(f.id), "queued task was not cancelled on EPIPE");
            f.ReleaseBlocker();
            return f.SignalShutdown();
        }
    };
    f.Run();
}

void TestModifyRequestFailure() {
    // Цель: отказ MOD до Submit; соединение удалено, задача не поставлена в очередь, устаревшее событие безопасно.
    Fixture f(true);
    ArmCtlFault(target_fd, EPOLL_CTL_MOD, 0);
    f.poller.steps = {
        [&] { return f.ReadEvent(); },
        [&] {
            f.VerifyCtlRemoval("", 0);
            Check(!f.pool.Cancel(f.id), "task submitted despite MOD failure");
            return Event{f.id, EVENT_WRITE};
        },
        [&] { f.ReleaseBlocker(); return f.SignalShutdown(); }
    };
    f.Run();
}
void TestModifyResultFailure() {
    // Цель: отказ MOD при EAGAIN после частичного RESULT; клиент получает только отправленные байты, следующий клиент обслужен.
    send_steps = {{"RESULT 42\n", 2}, {"SULT 42\n", -1}, {"RESULT 42\n", 10}};
    Fixture f(false);
    f.poller.steps = {
        [&] { return f.ReadEvent(); },
        [&] { f.State(ConnectionState::WaitingResult, 0, 0, ""); ArmCtlFault(target_fd, EPOLL_CTL_MOD, EPOLLOUT); return f.ResultEvent(); },
        [&] { f.VerifyCtlRemoval("RE", 2); f.AddConnection(); f.SendRequest(); return f.ReadEvent(); },
        [&] { return f.ResultEvent(); },
        [&] { return f.ShutdownEvent("RESULT 42\n"); }
    };
    f.Run();
}
void TestModifyQueueFailure() {
    // Цель: отказ MOD при EAGAIN после частичного QUEUE; ожидающая задача отменена и соединение удалено.
    send_steps = {{"QUEUE 1\n", 2}, {"EUE 1\n", -1}};
    Fixture f(true);
    // Первый MOD (переход в WaitingResult) должен пройти, второй (EPOLLOUT) — отказать.
    ArmCtlFault(target_fd, EPOLL_CTL_MOD, EPOLLOUT);
    f.poller.steps = {
        [&] { return f.ReadEvent(); },
        [&] {
            f.VerifyCtlRemoval("QU", 2);
            Check(!f.pool.Cancel(f.id), "queued task not cancelled on MOD failure");
            f.ReleaseBlocker(); return f.SignalShutdown();
        }
    };
    f.Run();
}
void TestModifyFinishQueueFailure() {
    // Цель: отказ MOD при снятии EPOLLOUT после полной отправки QUEUE; ожидающая задача отменена.
    send_steps = {{"QUEUE 1\n", 2}, {"EUE 1\n", -1}, {"EUE 1\n", 6}};
    Fixture f(true);
    f.poller.steps = {
        [&] { return f.ReadEvent(); },
        [&] {
            f.State(ConnectionState::WaitingResult, EVENT_WRITE, 2, "QUEUE 1\n");
            f.Receive("QU"); ArmCtlFault(target_fd, EPOLL_CTL_MOD, 0); return f.WriteEvent();
        },
        [&] {
            f.VerifyCtlRemoval("EUE 1\n", 3);
            Check(!f.pool.Cancel(f.id), "queued task not cancelled after FinishWrite failure");
            f.ReleaseBlocker(); return f.SignalShutdown();
        }
    };
    f.Run();
}
void TestAddFailure() {
    // Цель: отказ ADD откатывает добавление в ConnectionManager, закрывает fd и сохраняет errno.
    EpollPoller poller;
    ConnectionManager connections(poller);
    int sockets[2];
    Check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sockets) == 0, "socketpair failed");
    UniqueFd server(sockets[0]), peer(sockets[1]);
    const int fd = server.get();
    ArmCtlFault(fd, EPOLL_CTL_ADD, EPOLLIN | EPOLLRDHUP);
    const auto id = connections.Add(std::move(server));
    const int saved_errno = errno;
    Check(id == 0 && saved_errno == EIO, "ADD failure or errno not propagated");
    VerifyCtlFault();
    Check(connections.Find(CLIENT_ID) == nullptr, "failed ADD left a connection");
    Check(::fcntl(fd, F_GETFD) == -1 && errno == EBADF, "ADD failure leaked descriptor");
    Check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sockets) == 0, "second socketpair failed");
    server.reset(sockets[0]); peer.reset(sockets[1]);
    const auto next = connections.Add(std::move(server));
    Check(next != 0 && connections.Find(next), "next ADD failed");
    connections.Remove(next);
    Check(connections.Find(next) == nullptr, "second connection not removed");
}
void TestModifyStateFailure() {
    // Цель: ConnectionManager::Modify не меняет interest_events при ошибке epoll_ctl и сохраняет errno.
    Fixture f(false);
    const auto original = f.connections.Find(f.id)->interest_events;
    ArmCtlFault(target_fd, EPOLL_CTL_MOD, EPOLLOUT);
    const int rc = f.connections.Modify(f.id, EVENT_WRITE);
    const int saved_errno = errno;
    Check(rc == -1 && saved_errno == EIO, "MOD failure or errno not propagated");
    VerifyCtlFault();
    const auto* conn = f.connections.Find(f.id);
    Check(conn && conn->interest_events == original && f.poller.interest == original, "failed MOD changed interest");
    Check(f.connections.Modify(f.id, EVENT_WRITE) == 0, "MOD retry failed");
    Check(f.connections.Find(f.id)->interest_events == EVENT_WRITE, "successful MOD not reflected");
}
void TestDeleteFailure() {
    // Цель: отказ DEL после RESULT не мешает закрыть fd и обслужить следующее соединение.
    send_steps = {{"RESULT 42\n", 10}, {"RESULT 42\n", 10}};
    Fixture f(false);
    f.poller.steps = {
        [&] { return f.ReadEvent(); },
        [&] { ArmCtlFault(target_fd, EPOLL_CTL_DEL); return f.ResultEvent(); },
        [&] { f.VerifyCtlRemoval("RESULT 42\n", 1); f.AddConnection(); f.SendRequest(); return f.ReadEvent(); },
        [&] { return f.ResultEvent(); },
        [&] { return f.ShutdownEvent("RESULT 42\n"); }
    };
    f.Run();
}

}

int main(int argc, char** argv) {
    try {
        Check(argc == 2, "expected test case name");
        const std::string name = argv[1];
        if (name == "result_partial") TestResultPartial();
        else if (name == "queue_partial") TestQueuePartial();
        else if (name == "queue_result_overlap") TestQueueResultOverlap();
        else if (name == "result_epipe") TestResultEpipe();
        else if (name == "queue_epipe") TestQueueEpipe();
        else if (name == "modify_request_failure") TestModifyRequestFailure();
        else if (name == "modify_result_failure") TestModifyResultFailure();
        else if (name == "modify_queue_failure") TestModifyQueueFailure();
        else if (name == "modify_finish_queue_failure") TestModifyFinishQueueFailure();
        else if (name == "add_failure") TestAddFailure();
        else if (name == "modify_state_failure") TestModifyStateFailure();
        else if (name == "delete_failure") TestDeleteFailure();
        else throw std::runtime_error("unknown case");
        std::cout << "OK   " << name << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << (argc > 1 ? argv[1] : "") << ": " << e.what() << '\n';
        return 1;
    }
}
