
#include "EventLoop.hpp"
#include "ConnectionManager.hpp"
#include "my_utils.hpp"
#include <cerrno>
#include <cstddef>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

EventLoop::EventLoop(int server_fd, IEventPoller& poller, ConnectionManager& connections, ThreadPool& thread_pool)
    : server_fd_(server_fd),
      poller_(poller),
      connections_(connections),
      thread_pool_(thread_pool) {}

int EventLoop::Run() {
	Event events[MAX_EVENTS];
	while (true) {
		int nfds = poller_.Wait(events, MAX_EVENTS, -1);
		if (nfds == -1) {
			const int saved_errno = errno;
			if (saved_errno != EINTR) {
				Log("Wait()", saved_errno);
				return 1;
			}
			continue;
		}
		for (int i = 0; i < nfds; ++i) {
			const Event& event = events[i];

			if (event.id == LISTEN_ID) {
				if (event.events & (EVENT_ERROR | EVENT_HUP)) {
					Log("Listening socket failure");
					return 1;
				}

				if (!(event.events & EVENT_READ)) {
					continue;
				}
                HandleAccept();

			} else if (event.id == THREAD_POOL_ID) {
				if (event.events & (EVENT_ERROR | EVENT_HUP)) {
					Log("ThreadPool eventfd failure");
					return 1;
				}
				if (event.events & EVENT_READ) {
					if (!HandleThreadPoolResults()) {
						return 1;
					}
				}

			} else {
				HandleClientEvent(event);
			}
		}
	}
	return 0; }

void EventLoop::HandleAccept() {
	// Приём новых соединений
	int client_fd = accept4(server_fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (client_fd < 0) {
		const int saved_errno = errno;
		if (saved_errno == EINTR || saved_errno == EAGAIN || saved_errno == EWOULDBLOCK) {
			return;
		}
		Log("accept4()", saved_errno);
		return;
	}
	uint64_t id = connections_.Add(client_fd);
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
		connections_.Remove(event.id);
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
				connections_.Remove(event.id);
				break;
			}

			if (event.events & EVENT_WRITE) {
				HandleWrite(*conn);
			}
			break;
	}
}

void EventLoop::HandleRead(Connection& conn) {
	char buffer[MAX_REQUEST_SIZE];
	while (true) {
		ssize_t received = recv(conn.fd, buffer, sizeof(buffer), 0);
		if (received > 0) {
			conn.read_buffer.append(buffer, received);
			auto pos = conn.read_buffer.find('\n');

			if (pos != std::string::npos) {
				if (pos > MAX_REQUEST_SIZE) {
					connections_.RemoveWithLog("Message too long", conn.id);
					return;
				}

				conn.read_buffer.erase(pos);
				Task task{};
				if (!PrepareTask(conn, task)) {
					connections_.RemoveWithLog("Invalid request", conn.id);
					return;
				}

				conn.state = ConnectionState::WaitingResult;
				if (connections_.Modify(conn.id, 0) < 0) {
					const int saved_errno = errno;
					connections_.RemoveWithLog("connections.Modify()", conn.id, saved_errno);
					return;
				}

				std::size_t position = thread_pool_.Submit(task);
				if (position > 0) {
					conn.write_buffer = "QUEUE " + std::to_string(position) + "\n";
					conn.bytes_sent = 0;
					HandleWrite(conn);
                }
				return;
			}

			if (conn.read_buffer.size() > MAX_REQUEST_SIZE) {
				connections_.RemoveWithLog("Message too long", conn.id);
				return;
			}
		} else if (received == 0) {
			connections_.RemoveWithLog("Connection closed before complete request", conn.id);
			return;
		} else {
			const int saved_errno = errno;
			if (saved_errno == EINTR) {
				continue;
			} else if (saved_errno == EAGAIN || saved_errno == EWOULDBLOCK) {
				return;
			} else {
				connections_.RemoveWithLog("HandleRead()", conn.id, saved_errno);
				return;
			}
		}
	}
}

void EventLoop::HandleWrite(Connection& conn) {
	while (conn.bytes_sent < conn.write_buffer.size()) {
		ssize_t sent = send(conn.fd, conn.write_buffer.data() + conn.bytes_sent, conn.write_buffer.size() - conn.bytes_sent, 0);

		if (sent > 0) {
			conn.bytes_sent += sent;
			continue;
		} else if (sent == 0) {
			connections_.Remove(conn.id);
			return;
		} else {
			const int saved_errno = errno;
			if (saved_errno == EINTR) {
				continue;
			} else if (saved_errno == EAGAIN || saved_errno == EWOULDBLOCK) {
				if (connections_.Modify(conn.id, EVENT_WRITE) < 0) {
					const int modify_errno = errno;
					connections_.RemoveWithLog("connections.Modify()", conn.id, modify_errno);
				}
				return;
			} else {
				connections_.RemoveWithLog("HandleWrite()", conn.id, saved_errno);
				return;
			}
		}
	}
	if (conn.state == ConnectionState::WaitingResult) {
		conn.write_buffer.clear();
		conn.bytes_sent = 0;
		if (connections_.Modify(conn.id, 0) < 0) {
			const int modify_errno = errno;
			connections_.RemoveWithLog("connections.Modify()", conn.id, modify_errno);
		}
	} else {
		connections_.Remove(conn.id);
	}
}

bool EventLoop::HandleThreadPoolResults() {
	uint64_t value = 0;
	while (true) {
		ssize_t received = read(thread_pool_.GetEventFd(), &value, sizeof(value));
		if (received == static_cast<ssize_t>(sizeof(value))) {
			break;
		} else if (received == -1) {
			const int saved_errno = errno;
			if (saved_errno == EINTR) {
				continue;
			} else if (saved_errno == EAGAIN) {
				break;
			}
			Log("HandleThreadPoolResults()", saved_errno);
		} else {
			Log("Unexpected total count of bytes received");
		}
		return false;
	}

	auto results = thread_pool_.TakeResults();
	while (!results.empty()) {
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
