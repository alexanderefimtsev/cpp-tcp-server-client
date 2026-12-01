#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <netinet/in.h> // Структуры адресов (интернета)
#include <poll.h>
#include <queue>
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/socket.h> // Основные функции сокетов
#include <system_error>
#include <thread>
#include <unistd.h> // Для функции close()
#include <vector>

constexpr std::size_t MAX_REQUEST_SIZE = 1024;

enum class TaskStatus { Pending, Ready, Cancelled };

struct Task {
	int first = 0;
	int second = 0;
	int delay_ms = 5000;
	int client_fd = -1;
	TaskStatus status = TaskStatus::Pending;
};

std::queue<std::shared_ptr<Task>> tasks;
std::mutex queue_mutex;
std::mutex cout_mutex;
std::condition_variable cv;
int active_workers = 0;
bool stopping = false;

std::string GetTimestamp() {
	using namespace std::chrono;

	auto now = system_clock::now();
	auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;

	std::time_t time = system_clock::to_time_t(now);
	std::tm tm{};
	localtime_r(&time, &tm); // macOS / Linux

	std::ostringstream oss;
	oss << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") << '.' << std::setfill('0') << std::setw(3) << ms.count();
	return oss.str();
}

void Log(const std::string& message, int error = -1) {
	std::lock_guard<std::mutex> lock(cout_mutex);

	std::cout << "[" << GetTimestamp() << "] " << message;

	if (error != -1) {
		std::error_code ec(error, std::generic_category());
		std::cout << ": " << ec.message() << " (errno=" << error << ")";
	}

	std::cout << '\n';
}

int GetRemainingTimeout(const std::chrono::steady_clock::time_point& deadline) {
	auto remaining = deadline - std::chrono::steady_clock::now();
	if (remaining <= std::chrono::milliseconds(0)) {
		return 0;
	}

	auto remaining_ms_rounded = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
	if (std::numeric_limits<int>::max() < remaining_ms_rounded) {
		remaining_ms_rounded = std::numeric_limits<int>::max();
	}
	int remaining_ms = static_cast<int>(remaining_ms_rounded);

	return remaining_ms;
}

bool HasSocketFailure(int client_fd, int timeout_ms = 0) {
	if (client_fd < 0) {
		Log("Invalid socket descriptor");
		return true;
	}
	constexpr int max_eintr_retries = 3;
	int eintr_retries = 0;

	struct pollfd pfd{};
	pfd.fd = client_fd;
	pfd.events = 0;

	timeout_ms = std::max(0, timeout_ms);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (true) {
		int result = poll(&pfd, 1, timeout_ms);
		if (result == -1) {
			const int saved_errno = errno;
			if (saved_errno != EINTR) {
				Log("Poll", saved_errno);
				return true;
			}
			if (timeout_ms == 0) {
				++eintr_retries;
				if (eintr_retries >= max_eintr_retries) {
					Log("Poll EINTR retry limit reached", saved_errno);
					return true;
				}
			}
			timeout_ms = GetRemainingTimeout(deadline);
			continue;
		}

		if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
			Log("Socket failure detected");
			return true;
		}
		return false;
	}
}

bool SendAll(const std::string& response, int client_fd) {
	size_t totalSent = 0;
	while (totalSent < response.size()) {
		ssize_t bytesSent = send(client_fd, response.c_str() + totalSent, response.size() - totalSent, 0);
		if (bytesSent < 0) {
			const int saved_errno = errno;
			if (saved_errno != EINTR) {
				Log("SendAll", saved_errno);
				return false;
			}

			Log("send() interrupted by signal. Retrying...");
			continue;
		}
		if (bytesSent == 0) {
			return false;
		}
		totalSent += bytesSent;
	}
	return true;
}

void Worker(int id) {
	while (true) {
		std::shared_ptr<Task> task_ptr;
		bool notify_shutdown = false;
		{
			std::unique_lock<std::mutex> lock(queue_mutex);
			cv.wait(lock, [&] { return (!tasks.empty() && tasks.front()->status != TaskStatus::Pending) || (stopping && tasks.empty()); });
			if (tasks.empty() && stopping) {
				break;
			}
			task_ptr = tasks.front();
			tasks.pop();
			if (task_ptr->status == TaskStatus::Ready) {
				++active_workers;
			}
			notify_shutdown = stopping && tasks.empty();
		}
		if (notify_shutdown) {
			cv.notify_all();
		}

		Task& task = *task_ptr;
		if (task.status == TaskStatus::Ready) {
			bool failure = HasSocketFailure(task.client_fd);
			if (!failure) {
				// Обработка начало
				failure = HasSocketFailure(task.client_fd, task.delay_ms);
				// Обработка конец

				if (!failure) {
					std::string response = "RESULT " + std::to_string(task.first * task.second) + '\n';
					bool sent = SendAll(response, task.client_fd);

					if (!sent) {
						Log("Send failed. Worker: " + std::to_string(id));
					} else {
						std::ostringstream oss;
						oss << "Processed: " << " Id: " << id << "\t" << task.first << "*" << task.second << "=" << task.first * task.second;
						Log(oss.str());
					}

				} else {
					Log("Task cancelled before sending result. Worker: " + std::to_string(id));
				}
			} else {
				Log("Task cancelled before processing. Worker: " + std::to_string(id));
			}
		}
		// Важно!!!
		close(task.client_fd);
		if (task.status == TaskStatus::Ready) {
			std::lock_guard<std::mutex> lock(queue_mutex);
			--active_workers;
		}
	}
}

bool ReceiveTask(int client_fd, Task& task, int timeout_ms = 3000) {
	char buffer[1024];
	std::string received_data;
	ssize_t bytesReceived = 0;
	
	struct pollfd pfd{};
	pfd.fd = client_fd;
	pfd.events = POLLIN;

	timeout_ms = std::max(0, timeout_ms);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

	while (true) {
		int remaining_ms = GetRemainingTimeout(deadline);
		if (remaining_ms == 0) {
			Log("Request receive timeout");
			return false;
		} else {
			int result = poll(&pfd, 1, remaining_ms);
			const int saved_errno = errno;
			if (result < 0) {
				Log("ReceiveTask:poll()", saved_errno);
				if (saved_errno != EINTR) {
					return false;
				}
				continue;
			} else if (result == 0) {
				Log("Request receive timeout");
				return false;
			} else {
				std::string message;
				if (pfd.revents & POLLNVAL) {
					message = "Invalid socket descriptor";
				} else {
					if (!(pfd.revents & POLLIN)) {
						if (pfd.revents & POLLERR) {
							message = "Socket error.";
						}

						if (pfd.revents & POLLHUP) {
							message = "Connection closed";
						}

						if (message.size() == 0) {
							message = "Unexpected poll events: " + std::to_string(pfd.revents);
						}
					}
				}
				if (message.size() > 0) {
					Log(message);
					return false;
				}
			}
		}
		// POLLIN received
		bytesReceived = recv(client_fd, buffer, sizeof(buffer), MSG_DONTWAIT);
		if (bytesReceived < 0) {
			const int saved_errno = errno;
			Log("ReceiveTask:recv()", saved_errno);
			if (saved_errno != EINTR && saved_errno != EAGAIN && saved_errno != EWOULDBLOCK) {
				return false;
			}
			continue;
		}
		if (bytesReceived == 0) {
			return false;
		}
		received_data.append(buffer, bytesReceived);
		std::string::size_type found = received_data.find('\n');
		if (found != std::string::npos) {
			if (found > MAX_REQUEST_SIZE) {
				return false;
			}
			// Received end of message '\n
			received_data.erase(found);
			break;
		}
		if (received_data.size() > MAX_REQUEST_SIZE) {
			return false;
		}
	};

	std::istringstream stream(received_data);
	stream >> task.first >> task.second >> task.delay_ms;
	if (stream.fail()) {
		return false;
	}

	if (task.delay_ms < 0) {
		return false;
	}
	task.client_fd = client_fd;

	return true;
}

int main(int argc, char* argv[]) {
	int worker_count = 3;
	bool invalid_param = true;

	// Проверка аргументов
	switch (argc) {
	case 2:
		try {
			size_t pos = 0;
			std::string argument = argv[1];
			worker_count = std::stoi(argument, &pos);
			if (pos != argument.size() || worker_count < 1 || worker_count > 100) {
				break;
			}
		} catch (const std::exception&) {
			break;
		}
		[[fallthrough]];
	case 1:
		invalid_param = false;
		break;
	}
	if (invalid_param) {
		Log("Invalid parameter!");
		return 1;
	}

	// 0. Игнорирование SIGPIPE (Защита сервера от сигнала SIGPIPE)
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
		return 1;
	}

	// 1. Создаем сокет
	int sockfd = socket(AF_INET, SOCK_STREAM, 0);

	if (sockfd < 0) {
		// Если вернулось -1 (ошибка)
		Log("Failed to create the socket!");
		return 1;
	}
	// 1.1 Установка опций сокета
	int opt = 1;

	if (setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == -1) {
		const int saved_errno = errno;
		Log("setsockopt(SO_REUSEADDR) failed", saved_errno);
		close(sockfd);
		return 1;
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
		return 1;
	}
	Log("Server bound to port 8080");

	// 4. Listen (Прослушивание)
	// Функция принимает (сокет, размер очереди)
	if (listen(sockfd, 3) < 0) {
		// std::cout << "Listen failed!" << std::endl;
		const int saved_errno = errno;
		Log("Listen failed", saved_errno);
		close(sockfd);
		return 1;
	}
	Log("Server is listening...");
	Log("Total workers: " + std::to_string(worker_count));

	// ThreadPool
	std::vector<std::thread> thpool;
	for (int i = 0; i < worker_count; ++i) {
		thpool.emplace_back(Worker, i);
	}

	int rc = 0;
	while (true) {
		sockaddr_in client_addr{};
		socklen_t addr_len = sizeof(client_addr);

		int client_fd = accept(sockfd, reinterpret_cast<sockaddr*>(&client_addr), &addr_len);
		if (client_fd < 0) {
			const int saved_errno = errno;
			if (saved_errno != EINTR) {
				Log("accept", saved_errno);
				rc = 1;
				break;
			}
			continue;
		}
		Log("Client connected: " + std::to_string(client_fd));
		auto task = std::make_shared<Task>();
		std::size_t queue_position = 0;
		if (ReceiveTask(client_fd, *task)) {
			{
				std::lock_guard<std::mutex> lock(queue_mutex);
				size_t free_workers = worker_count - active_workers;
				if (tasks.size() >= free_workers) {
					queue_position = tasks.size() - free_workers + 1;
				}
				tasks.push(task);
			}
			bool sent = false;
			if (queue_position > 0) {
				std::string message = "QUEUE " + std::to_string(queue_position) + '\n';
				sent = SendAll(message, client_fd);
			}

			{
				std::lock_guard<std::mutex> lock(queue_mutex);
				task->status = (queue_position > 0 && !sent) ? TaskStatus::Cancelled : TaskStatus::Ready;
			}
			cv.notify_one();
		} else {
			Log("Wrong parameters received!");
			close(client_fd);
		}
	}

	{
		std::lock_guard<std::mutex> lock(queue_mutex);
		stopping = true;
	}
	cv.notify_all();

	for (auto& th : thpool) {
		th.join();
	}

	close(sockfd);

	return rc;
}
/*
Такое поведение называется Busy Polling (активный опрос) — постоянная проверка готовности без перехода потока в состояние ожидания, приводящая к бесполезной
нагрузке на процессор.
*/