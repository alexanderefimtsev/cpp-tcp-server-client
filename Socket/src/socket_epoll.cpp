#include "ConnectionManager.hpp"
#include "EpollPoller.hpp"
#include "IEventPoller.hpp"
#include "my_utils.hpp"
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <netinet/in.h>
#include <string> // std::to_string()
#include <sstream>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h> // close()

constexpr int MAX_EVENTS = 64;
constexpr uint64_t LISTEN_ID = 0;
constexpr std::size_t MAX_REQUEST_SIZE = 1024;

int PrepareListenSocket() {
	// 0. Игнорирование SIGPIPE(Защита сервера от сигнала SIGPIPE)
	struct sigaction sa {};
	// SIG_IGN (Signal Ignore) — специальное значение,
	// указывающее операционной системе, что данный сигнал следует игнорировать.
	sa.sa_handler = SIG_IGN;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;

	/*
	Реализовано игнорирование сигнала SIGPIPE на уровне процесса.
	Ошибка записи в сокет с отключённым направлением передачи обрабатывается через код ошибки
	EPIPE, не приводя к завершению сервера.
	*/
	if (sigaction(SIGPIPE, &sa, nullptr) == -1) {
		const int saved_errno = errno;
		Log("Signal Ignore)", saved_errno);
		return -1;
	}

	// 1. Создаем сокет
	int sockfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);

	if (sockfd < 0) {
		// Если вернулось -1 (ошибка)
		Log("Failed to create the socket!");
		return -1;
	}
	// 1.1 Установка опций сокета
	int opt = 1;

	if (setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == -1) {
		const int saved_errno = errno;
		Log("setsockopt(SO_REUSEADDR) failed", saved_errno);
		close(sockfd);
		return -1;
	}

	// 2. Подготовка адреса
	// Структура sockaddr_in хранит данные о порте и IP
	sockaddr_in server_addr = {};

	server_addr.sin_family = AF_INET;
	// Сети требуют определенного порядка (Big Endian). htons (Host to
	// Network Short) гарантирует, что наш порт будет понят сетью правильно.
	server_addr.sin_port = htons(8080);

	// INADDR_ANY, что означает «слушать на всех доступных сетевых
	// интерфейсах»
	server_addr.sin_addr.s_addr = INADDR_ANY;

	// 3. Bind (Привязка)
	// Функция принимает (сокет, адрес, размер адреса)
	if (bind(sockfd, reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr)) < 0) {
		const int saved_errno = errno;
		Log("Bind failed", saved_errno);
		close(sockfd);
		return -1;
	}
	Log("Server bound to port 8080");

	// 4. Listen (Прослушивание)
	// Функция принимает (сокет, размер очереди)
	if (listen(sockfd, 3) < 0) {
		// std::cout << "Listen failed!" << std::endl;
		const int saved_errno = errno;
		Log("Listen failed", saved_errno);
		close(sockfd);
		return -1;
	}
	Log("Server is listening...");
	return sockfd;
}
bool PrepareResponse(Connection& conn) {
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

	conn.write_buffer = "RESULT " + std::to_string(static_cast<int64_t>(first) * second) + "\n";
	conn.bytes_sent = 0;
	return true;
}

void HandleWrite(Connection& conn, ConnectionManager& connections) {
	while (conn.bytes_sent < conn.write_buffer.size()) {
		ssize_t sent = send(conn.fd, conn.write_buffer.data() + conn.bytes_sent, conn.write_buffer.size() - conn.bytes_sent, 0);
		if (sent > 0) {
			conn.bytes_sent += sent;
			continue;
		} else if (sent == 0) {
			connections.Remove(conn.id);
			return;
		} else {
			if (errno == EINTR) {
				continue;
			} else if (errno == EAGAIN || errno == EWOULDBLOCK) {
				if (connections.Modify(conn.id, EVENT_WRITE) < 0) {
					Log("connections.Modify()", errno);
					connections.Remove(conn.id);
				}
				return;
			} else {
				Log("HandleWrite()", errno);
				connections.Remove(conn.id);
				return;
            }
        }
	}
	connections.Remove(conn.id);
	return;
}
void HandleRead(Connection& conn, ConnectionManager& connections) {
	char buffer[MAX_REQUEST_SIZE];
	while (true) {
		ssize_t received = recv(conn.fd, buffer, sizeof(buffer), 0);
		if (received > 0) {
			conn.read_buffer.append(buffer, received);
			auto pos = conn.read_buffer.find('\n');

			if (pos != std::string::npos) {
				if (pos > MAX_REQUEST_SIZE) {
					Log("Message too long!");
					connections.Remove(conn.id);
					return;
				}

				conn.read_buffer.erase(pos);
				if (!PrepareResponse(conn)) {
					Log("Invalid request");
					connections.Remove(conn.id);
					return;
                }

				HandleWrite(conn, connections);
				return;
			}

			if (conn.read_buffer.size() > MAX_REQUEST_SIZE) {
				Log("Message too long!");
				connections.Remove(conn.id);
				return;
			}
		} else if (received == 0) {
			Log("Connection closed before complete request");
			connections.Remove(conn.id);
			return;
		} else {
			if (errno == EINTR) {
				continue;
			} else if (errno == EAGAIN || errno == EWOULDBLOCK) {
				return;
			} else {
				Log("HandleTRead()", errno);
				connections.Remove(conn.id);
				return;
			}
		}
	}
}
int main() {

	EpollPoller poller(MAX_EVENTS);
	ConnectionManager connections(poller);
	Event events[MAX_EVENTS];

	int server_fd = PrepareListenSocket();
	if (server_fd < 0) {
		return 1;
	}

	if (poller.Add(server_fd, EVENT_READ, LISTEN_ID) < 0) {
		Log("poller.Add()", errno);
		close(server_fd);
		return 1;
	}
	while (true) {
		int nfds = poller.Wait(events, MAX_EVENTS, -1);
		if (nfds == -1) {
			if (errno != EINTR) {
				int saved_err = errno;
				Log("Wait()", saved_err);
				close(server_fd);
				return 1;
			}
			continue;
		}
		for (int i = 0; i < nfds; ++i) {
			const Event& event = events[i];

			if (event.id == LISTEN_ID) {
				if (event.events & (EVENT_ERROR | EVENT_HUP)) {
					Log("Listening socket failure");
					close(server_fd);
					return 1;
				}

				if (!(event.events & EVENT_READ)) {
					continue;
				}
				
				// Приём новых соединений
				int client_fd = accept4(server_fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
				if (client_fd < 0) {
					const int saved_errno = errno;
					if (saved_errno == EINTR || saved_errno == EAGAIN || saved_errno == EWOULDBLOCK) {
						continue;
					}
					Log("accept4()", saved_errno);
					continue;
				}
				uint64_t id = connections.Add(client_fd);
				if (id == 0) {
					Log("connections.Add()", errno);
					continue;
				}
				Log("Client connected: [" + std::to_string(id) + "]");
			} else {
				Connection* conn = connections.Find(event.id);
				if (conn == nullptr) {
					continue;
				}
				if (event.events & EVENT_ERROR) {
					connections.Remove(event.id);
					continue;
				}

				if (conn->write_buffer.empty()) {
					if (event.events & (EVENT_READ | EVENT_RDHUP | EVENT_HUP)) {
						HandleRead(*conn, connections);
					}
				} else {
					if (event.events & EVENT_HUP) {
						connections.Remove(event.id);
						continue;
					}

					if (event.events & EVENT_WRITE) {
						HandleWrite(*conn, connections);
					}
				}
			}
		}
	}

	close(server_fd);
	return 0;
}