#include "my_utils.hpp"
#include <cstddef>
#include <cstring>
#include <fcntl.h> // Нужен для fcntl (перевод в non-blocking)
#include <iostream>
#include <netinet/in.h>
#include <ostream>
#include <string>
#include <sys/epoll.h> // Нужен для epoll
#include <sys/socket.h>
#include <unistd.h> // Для функции close()
#include <unordered_map>

using std::to_string;

// Структура, которая хранит данные о конкретном соединении
struct ClientSession {
	// Буфер для накопления данных, которые пришли не полностью
	std::string buffer;

	// Здесь мы можем добавлять другие данные:
	// - ID клиента
	// - Время начала сессии
	// - Флаги (авторизован ли клиент и т.д.)
};

// Глобальная карта сессий: FD -> Сессия
// Мы используем unordered_map для быстрого доступа по номеру дескриптора
std::unordered_map<int, ClientSession> sessions;

int accept_client(int epoll_fd, int server_fd) {
	sockaddr_in client_addr{};
	socklen_t addr_len = sizeof(client_addr);
	while (true) {
		int client_fd = accept(server_fd, reinterpret_cast<sockaddr*>(&client_addr), &addr_len);
		if (client_fd < 0) {
			const int saved_errno = errno;
			if (saved_errno != EINTR) {
				Log("accept", saved_errno);
				return -1;
			}
			continue;
		}
		Log("Client connected: " + std::to_string(client_fd));
		if (!register_socket(epoll_fd, client_fd, EPOLLIN)) {
			const int saved_errno = errno;
			Log("epoll_ctl", saved_errno);
			return -1;
		}

		return client_fd;
	}
	return -1;
}

int main() {
	std::cout << "Rector & epoll\n";
	int server_fd = socket(AF_INET, SOCK_STREAM, 0);
	if (server_fd < 0) {
		int saved_errno = errno;
		Log("Cretate socket failed!", saved_errno);
		return 1;
	}

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(8080);
	addr.sin_addr.s_addr = INADDR_ANY;
	if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
		const int saved_errno = errno;
		Log("Listen failed", saved_errno);
		close(server_fd);
		return 1;
	}
	listen(server_fd, SOMAXCONN);

	// 3. Создаем объект epoll
	int epoll_fd = epoll_create1(0);
	if (epoll_fd < 1) {
		const int saved_errno = errno;
		Log("Epoll cretaed failed", saved_errno);
		close(server_fd);
		return 1;
	}

	// 4. Регистрация слушающего сокета в epoll
	if (!register_socket(epoll_fd, server_fd, EPOLLIN)) {
		close(server_fd);
		return 1;
	}
	Log("Server started on port 8080 using epoll... ");

	// 5. Бесконечный цикл Reactor
	const int MAX_EVENTS = 1024;
	epoll_event events[1024]{};
	while (true) {
		std::string received_data;
		int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, -1);
		for (int i = 0; i < nfds; ++i) {
			if (events[i].data.fd == server_fd) {
				Log("New connection coming!");
				int client_fd = accept_client(epoll_fd, server_fd);
				if (client_fd < 0)
					continue;
				Log("New client connected. FD: " + to_string(client_fd));

			} else {
				int current_fd = events[i].data.fd;
				char buffer[1024]{};
				int bytesReceived = recv(current_fd, buffer, sizeof(buffer), 0);
				if (bytesReceived < 0) {
					const int saved_errno = errno;
					Log("recv()", saved_errno);
					close(current_fd);
					continue;
				}
				if (bytesReceived == 0) {
					if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
						const int saved_errno = errno;
						Log("recv()", saved_errno);
						close(current_fd);
						continue;
					}
				}
				ClientSession& session = sessions[current_fd];

				session.buffer.append(buffer, bytesReceived);
				size_t pos = session.buffer.find('\n');
				if (pos != std::string::npos) {
					std::string message = session.buffer.substr(0, pos);
					session.buffer.erase(0, pos+1);
					Log("Data on client socket: " + received_data);
				}
				// Пока что просто отвечаем "OK" const
				const char* response = "RESULT 0\n";
				send(current_fd, response, strlen(response), 0);
			}
		}
	}

	// Close socket
	close(server_fd);
	close(epoll_fd);

	return 0;
}