#include "TcpServer.hpp"
#include "EventLoop.hpp"
#include "IEventPoller.hpp"
#include "ServerConstants.hpp"
#include "Utils.hpp"
#include <cerrno>
#include <cstddef>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>

TcpServer::TcpServer(std::size_t worker_count, int signal_fd)
    : signal_fd_(signal_fd),
      poller_(MAX_EVENTS),
      connections_(poller_),
      worker_pool_(worker_count) {}

int TcpServer::Run() {

	if (!PrepareListenSocket()) {
		return 1;
	}

	if (!RegisterDescriptors()) {
		return 1;
	}

	EventLoop event_loop{server_fd_.get(), signal_fd_, poller_, connections_, worker_pool_};
	return event_loop.Run();
}

bool TcpServer::PrepareListenSocket() {
	// 1. Создаем сокет
	server_fd_.reset(socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
	if (!server_fd_) {
		const int saved_errno = errno;
		Log("Failed to create the socket!", saved_errno);
		return false;
	}
	// 1.1 Установка опций сокета
	int opt = 1;

	if (setsockopt(server_fd_.get(), SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == -1) {
		const int saved_errno = errno;
		Log("setsockopt(SO_REUSEADDR) failed", saved_errno);
		return false;
	}

	// 2. Подготовка адреса
	// Структура sockaddr_in хранит данные о порте и IP
	sockaddr_in server_addr = {};

	server_addr.sin_family = AF_INET;
	// Сети требуют определенного порядка (Big Endian). htons (Host to
	// Network Short) гарантирует, что наш порт будет понят сетью правильно.
	server_addr.sin_port = htons(SERVER_PORT);

	// INADDR_ANY, что означает «слушать на всех доступных сетевых
	// интерфейсах»
	server_addr.sin_addr.s_addr = INADDR_ANY;

	// 3. Bind (Привязка)
	// Функция принимает (сокет, адрес, размер адреса)
	if (bind(server_fd_.get(), reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr)) < 0) {
		const int saved_errno = errno;
		Log("Bind failed", saved_errno);
		return false;
	}
	Log("Server bound to port " + std::to_string(SERVER_PORT));

	// 4. Listen (Прослушивание)
	// Функция принимает (сокет, размер очереди)
	if (listen(server_fd_.get(), LISTEN_BACKLOG) < 0) {
		const int saved_errno = errno;
		Log("Listen failed", saved_errno);
		return false;
	}
	Log("Server is listening...");
	return true;
}

bool TcpServer::RegisterDescriptors() {
	if (poller_.Add(signal_fd_, EVENT_READ, SIGNAL_ID) < 0) {
		const int saved_errno = errno;
		Log("poller.Add() signalfd", saved_errno);
		return false;
	}

	if (poller_.Add(server_fd_.get(), EVENT_READ, LISTEN_ID) < 0) {
		const int saved_errno = errno;
		Log("poller.Add() Listen", saved_errno);
		return false;
	}

	if (poller_.Add(worker_pool_.GetEventFd(), EVENT_READ, WORKER_POOL_ID) < 0) {
		const int saved_errno = errno;
		Log("poller.Add() eventfd", saved_errno);
		return false;
	}

	return true;
}
