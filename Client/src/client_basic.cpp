#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <netinet/in.h> // Структуры адресов (интернета)
#include <random>
#include <sstream>
#include <string>
#include <sys/socket.h> // Основные функции сокетов
#include <unistd.h>     // Для функции close()

std::mt19937 gen(std::random_device{}());
std::uniform_int_distribution<int> dist(1, 100);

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

void Log(const std::string& message) { std::cout << "[" << GetTimestamp() << "] " << message << '\n'; }

void ProcessMessage(const std::string& message) {
	// Разбор и обработка сообщения
	std::string cmd;
	int value;
	std::istringstream iss(message);
	if (!(iss >> cmd >> value)) {
		Log("Invalid message: " + message);
		return;
	}

	if (cmd == "QUEUE") {
		Log("Queue position: " + std::to_string(value));
	} else if (cmd == "RESULT") {
		Log("Result: " + std::to_string(value));
	} else {
		Log("Unknown command: " + message);
	}
}

int main() {
	int sockfd = socket(AF_INET, SOCK_STREAM, 0);
	if (sockfd < 0) {
		Log("Failed to create the socket!");
		return 1;
	}

	sockaddr_in server_addr = {};
	server_addr.sin_family = AF_INET;
	server_addr.sin_port = htons(8080);

	// Указываем локальный адрес (Loopback)
	// INADDR _LOOPBACK — это 127.0.0.1
	server_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	std::ostringstream oss;
	oss << "Connecting to: " << inet_ntoa(server_addr.sin_addr) << ":" << ntohs(server_addr.sin_port);
	Log(oss.str());
	// 3. Подключение к серверу
	// Функция connect принимает (сокет, адрес, размер адреса)
	if (connect(sockfd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
		Log("Failed to connect to server!");
		close(sockfd);
		return 1;
	}
	Log("Connected to server successfully!");
	// 4. Отправить данные серверу
	std::ostringstream response;
	response << dist(gen) << " " << dist(gen) << " " << 10000 <<'\n';

	std::string message = response.str();

	ssize_t bytesSent = send(sockfd, message.c_str(), message.size(), 0);

	if (bytesSent < 0) {
		perror("send");
	} else {
		Log("Sent " + std::to_string(bytesSent) + " bytes to server.");
	}

	// 5. Получить ответ от сервера
	char buffer[1024];
	ssize_t bytesReceived = 0;
	std::string received_data;
	std::string rcvd_msg;
	do {
		bytesReceived = recv(sockfd, buffer, sizeof(buffer), 0);
		if (bytesReceived > 0) {
			received_data.append(buffer, bytesReceived);

			std::string::size_type found;
			while ((found = received_data.find('\n')) != std::string::npos) {
				std::string rcvd_msg = received_data.substr(0, found);
				received_data.erase(0, found + 1);
				ProcessMessage(rcvd_msg);
			}
		}
	} while (bytesReceived > 0);

	if (bytesReceived == 0) {
		Log("Server disconnected.");
	} else {
		perror("recv");
	}

	close(sockfd);
	return 0;
}