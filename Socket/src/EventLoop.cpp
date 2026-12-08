
#include "EventLoop.hpp"
#include "ConnectionManager.hpp"
#include "IEventPoller.hpp"
#include "ServerConstants.hpp"
#include "Task.hpp"
#include "UniqueFd.hpp"
#include "Utils.hpp"
#include "WorkerPool.hpp"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace {
bool IsWouldBlock(int error) noexcept { return error == EAGAIN || error == EWOULDBLOCK; }
} // namespace

EventLoop::EventLoop(int server_fd, int signal_fd, IEventPoller& poller, ConnectionManager& connections, WorkerPool& worker_pool)
    : server_fd_(server_fd),
      signal_fd_(signal_fd),
      poller_(poller),
      connections_(connections),
      worker_pool_(worker_pool) {}

int EventLoop::Run() {
	Event events[MAX_EVENTS];
	while (true) {
		worker_pool_.RethrowWorkerError();

		int timeout = connections_.GetReadWaitTimeout();

		timeout = timeout < 0 ? MAX_EPOLL_TIMEOUT_MS : std::min(timeout, MAX_EPOLL_TIMEOUT_MS);
		int nfds = poller_.Wait(events, MAX_EVENTS, timeout);
		if (nfds == -1) {
			const int saved_errno = errno;
			if (saved_errno != EINTR) {
				Log("Wait()", saved_errno);
				return 1;
			}
			continue;
		}

		worker_pool_.RethrowWorkerError();

		HandleTimeouts();
		for (int i = 0; i < nfds; ++i) {
			const Event& event = events[i];
			auto rc = DispatchEvent(event);
			if (rc == EventResult::Error) {
				return 1;
			} else if (rc == EventResult::Shutdown) {
				return 0;
			}
		}
	}
	return 0;
}

void EventLoop::HandleAccept() {
	// Приём новых соединений
	UniqueFd client_fd(accept4(server_fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
	if (!client_fd) {
		const int saved_errno = errno;
		if (saved_errno == EINTR || IsWouldBlock(saved_errno)) {
			return;
		}
		Log("accept4()", saved_errno);
		return;
	}
	uint64_t id = connections_.Add(std::move(client_fd));
	if (id == 0) {
		const int saved_errno = errno;
		Log("connections.Add()", saved_errno);
		return;
	}
	Log("Client connected: [" + std::to_string(id) + "]");
}

void EventLoop::HandleClientEvent(const Event& event) {
	Connection* conn = connections_.Find(event.id);
	if (conn == nullptr) {
		return;
	}
	if (event.events & EVENT_ERROR) {
		RemoveConnection(event.id);
		return;
	}

	switch (conn->state) {
		case ConnectionState::Reading:
			if (event.events & (EVENT_READ | EVENT_RDHUP | EVENT_HUP)) {
				HandleRead(*conn);
			}
			break;

		case ConnectionState::WaitingResult:
		case ConnectionState::Writing:
			if (event.events & EVENT_HUP) {
				RemoveConnection(event.id);
				break;
			}

			if (event.events & EVENT_WRITE) {
				HandleWrite(*conn);
			}
			break;
	}
}

EventLoop::EventResult EventLoop::DispatchEvent(const Event& event) {
	if (event.id == LISTEN_ID) {
		if (event.events & (EVENT_ERROR | EVENT_HUP)) {
			Log("Listening socket failure");
			return EventResult::Error;
		}

		if (!(event.events & EVENT_READ)) {
			return EventResult::Continue;
		}
		HandleAccept();

	} else if (event.id == WORKER_POOL_ID) {
		if (event.events & (EVENT_ERROR | EVENT_HUP)) {
			Log("WorkerPool eventfd failure");
			return EventResult::Error;
		}
		if (event.events & EVENT_READ) {
			if (!HandleWorkerPoolResults()) {
				return EventResult::Error;
			}
		}
	} else if (event.id == SIGNAL_ID) {
		if (event.events & (EVENT_ERROR | EVENT_HUP)) {
			Log("Signal failure");
			return EventResult::Error;
		}
		if (event.events & EVENT_READ) {
			return HandleSignal();
		}
	} else {
		HandleClientEvent(event);
	}
	return EventResult::Continue;
}

EventLoop::EventResult EventLoop::HandleSignal() {
	signalfd_siginfo sfdi{};
	while (true) {
		ssize_t received = read(signal_fd_, &sfdi, sizeof(sfdi));
		if (received == static_cast<ssize_t>(sizeof(sfdi))) {
			if (sfdi.ssi_signo == SIGINT) {
				Log("SIGINT received. Shutting down server.");
				break;
			} else if (sfdi.ssi_signo == SIGTERM) {
				Log("SIGTERM received. Shutting down server.");
				break;
			}
			return EventResult::Continue;
		} else if (received == -1) {
			const int saved_errno = errno;
			if (saved_errno == EINTR) {
				continue;
			} else if (IsWouldBlock(saved_errno)) {
				return EventResult::Continue;
			}
			Log("EventLoop::HandleSignal()", saved_errno);
			return EventResult::Error;
		} else {
			Log("Unexpected total count of bytes received");
			return EventResult::Error;
		}
	}
	return EventResult::Shutdown;
}

void EventLoop::HandleRequest(Connection& conn) {
	Task task{};
	if (!PrepareTask(conn, task)) {
		RemoveConnection(conn.id, "Invalid request");
		return;
	}

	conn.state = ConnectionState::WaitingResult;
	if (!ModifyOrRemove(conn.id, 0)) {
		return;
	}

	std::size_t position = worker_pool_.Submit(task);
	if (position > 0) {
		conn.write_buffer = "QUEUE " + std::to_string(position) + "\n";
		conn.bytes_sent = 0;
		HandleWrite(conn);
	}
}

void EventLoop::HandleRead(Connection& conn) {
	char buffer[MAX_REQUEST_SIZE];
	while (true) {
		ssize_t received = recv(conn.fd.get(), buffer, sizeof(buffer), 0);
		if (received > 0) {
			conn.read_buffer.append(buffer, received);
			auto pos = conn.read_buffer.find('\n');

			if (pos != std::string::npos) {
				if (pos > MAX_REQUEST_SIZE) {
					RemoveConnection(conn.id, "Message too long");
					return;
				}

				conn.read_buffer.erase(pos);
				HandleRequest(conn);
				return;
			}

			if (conn.read_buffer.size() > MAX_REQUEST_SIZE) {
				RemoveConnection(conn.id, "Message too long");
				return;
			}
		} else if (received == 0) {
			RemoveConnection(conn.id, "Connection closed before complete request");
			return;
		} else {
			const int saved_errno = errno;
			if (saved_errno == EINTR) {
				continue;
			} else if (IsWouldBlock(saved_errno)) {
				return;
			} else {
				RemoveConnection(conn.id, "HandleRead()", saved_errno);
				return;
			}
		}
	}
}

void EventLoop::HandleWrite(Connection& conn) {
	while (conn.bytes_sent < conn.write_buffer.size()) {
		ssize_t sent = ::send(conn.fd.get(), conn.write_buffer.data() + conn.bytes_sent, conn.write_buffer.size() - conn.bytes_sent, MSG_NOSIGNAL);

		if (sent > 0) {
			conn.bytes_sent += sent;
			continue;
		} else if (sent == 0) {
			RemoveConnection(conn.id);
			return;
		} else {
			const int saved_errno = errno;
			if (saved_errno == EINTR) {
				continue;
			} else if (IsWouldBlock(saved_errno)) {
				ModifyOrRemove(conn.id, EVENT_WRITE);
				return;
			} else {
				RemoveConnection(conn.id, "HandleWrite()", saved_errno);
				return;
			}
		}
	}
	FinishWrite(conn);
}

void EventLoop::FinishWrite(Connection& conn) {
	if (conn.state == ConnectionState::WaitingResult) {
		conn.write_buffer.clear();
		conn.bytes_sent = 0;
		ModifyOrRemove(conn.id, 0);
	} else {
		RemoveConnection(conn.id);
	}
}

bool EventLoop::HandleWorkerPoolResults() {
	uint64_t value = 0;
	while (true) {
		ssize_t received = read(worker_pool_.GetEventFd(), &value, sizeof(value));
		if (received == static_cast<ssize_t>(sizeof(value))) {
			break;
		} else if (received == -1) {
			const int saved_errno = errno;
			if (saved_errno == EINTR) {
				continue;
			} else if (IsWouldBlock(saved_errno)) {
				break;
			}
			Log("HandleWorkerPoolResults()", saved_errno);
		} else {
			Log("Unexpected total count of bytes received");
		}
		return false;
	}

	worker_pool_.RethrowWorkerError();

	auto results = worker_pool_.TakeResults();
	while (!results.empty()) {
		worker_pool_.RethrowWorkerError();

		TaskResult result = results.front();
		results.pop();
		Connection* conn_ptr = connections_.Find(result.connection_id);
		if (conn_ptr == nullptr) {
			continue;
		}

		Connection& conn = *conn_ptr;
		if (conn.state != ConnectionState::WaitingResult) {
			continue;
		}
		conn.write_buffer += "RESULT " + std::to_string(result.result) + "\n";
		conn.state = ConnectionState::Writing;
		HandleWrite(conn);
	}
	return true;
}

bool EventLoop::PrepareTask(const Connection& conn, Task& task) {
	int first;
	int second;
	int delay_ms;

	std::istringstream stream(conn.read_buffer);
	stream >> first >> second >> delay_ms;
	if (stream.fail() || delay_ms < 0) {
		return false;
	}

	std::string extra;
	if (stream >> extra) {
		return false;
	}

	task.connection_id = conn.id;
	task.first = first;
	task.second = second;
	task.delay_ms = delay_ms;
	return true;
}

void EventLoop::RemoveConnection(uint64_t id, const std::string& message, int error) {
	Connection* conn_ptr = connections_.Find(id);
	if (conn_ptr == nullptr) {
		return;
	}

	Connection& conn = *conn_ptr;
	if (conn.state == ConnectionState::WaitingResult) {
		worker_pool_.Cancel(id);
	}

	if (message.empty()) {
		connections_.Remove(id);
	} else {
		connections_.RemoveWithLog(message, id, error);
	}
}

void EventLoop::HandleTimeouts() {
	auto expired = connections_.GetExpiredReadConnections();
	for (const auto& conn_id : expired) {
		RemoveConnection(conn_id, "Request timeout");
	}
}

bool EventLoop::ModifyOrRemove(uint64_t id, uint32_t events) {
	if (connections_.Modify(id, events) < 0) {
		const int saved_errno = errno;
		RemoveConnection(id, "connections.Modify()", saved_errno);
		return false;
	}
	return true;
}