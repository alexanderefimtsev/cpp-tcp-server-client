
#include "TcpServer.hpp"
#include "EventLoop.hpp"
#include "my_utils.hpp"
#include <cerrno>
#include <csignal>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

TcpServer::TcpServer(std::size_t worker_count)
    : poller_(MAX_EVENTS),
      connections_(poller_),
      thread_pool_(worker_count) {}

TcpServer::~TcpServer() {
	if (server_fd_ >= 0) {
		close(server_fd_);
		server_fd_ = -1;
	}
}

int TcpServer::Run() {
	if (!PrepareListenSocket()) {
		return 1;
	}
	if (!RegisterDescriptors()) {
		return 1;
    }

	EventLoop event_loop{server_fd_, poller_, connections_, thread_pool_};
    return event_loop.Run();
}

bool TcpServer::PrepareListenSocket() {
	// 0. Игнорирование SIGPIPE(Защита сервера от сигнала SIGPIPE)
	struct sigaction sa{};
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
		return false;
	}

	// 1. Создаем сокет
	server_fd_ = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (server_fd_ < 0) {
		const int saved_errno = errno;
		Log("Failed to create the socket!", saved_errno);
		return false;
	}
	// 1.1 Установка опций сокета
	int opt = 1;

	if (setsockopt(server_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == -1) {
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
	server_addr.sin_port = htons(8080);

	// INADDR_ANY, что означает «слушать на всех доступных сетевых
	// интерфейсах»
	server_addr.sin_addr.s_addr = INADDR_ANY;

	// 3. Bind (Привязка)
	// Функция принимает (сокет, адрес, размер адреса)
	if (bind(server_fd_, reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr)) < 0) {
		const int saved_errno = errno;
		Log("Bind failed", saved_errno);
		return false;
	}
	Log("Server bound to port 8080");

	// 4. Listen (Прослушивание)
	// Функция принимает (сокет, размер очереди)
	if (listen(server_fd_, 3) < 0) {
		// std::cout << "Listen failed!" << std::endl;
		const int saved_errno = errno;
		Log("Listen failed", saved_errno);
		return false;
	}
	Log("Server is listening...");
	return true;
}

bool TcpServer::RegisterDescriptors() {
	if (poller_.Add(server_fd_, EVENT_READ, LISTEN_ID) < 0) {
		const int saved_errno = errno;
		Log("poller.Add() Listen", saved_errno);
		return false;
	}
	if (poller_.Add(thread_pool_.GetEventFd(), EVENT_READ, THREAD_POOL_ID) < 0) {
		const int saved_errno = errno;
		Log("poller.Add() eventfd", saved_errno);
		return false;
	}

	return true;
}
