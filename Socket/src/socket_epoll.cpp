#include "ServerConstants.hpp"
#include "SignalFd.hpp"
#include "TcpServer.hpp"
#include "Utils.hpp"
#include <cstddef>
#include <exception>
#include <stdexcept>
#include <string>

int ParseWorkerCount(int argc, char* argv[]) {
	int worker_count = DEFAULT_WORKER_COUNT;

	// Проверка аргументов
	if (argc > 2) {
		throw std::invalid_argument("Wrong parametrs count");
	} else if (argc == 2) {
		size_t pos = 0;
		std::string argument = argv[1];
		worker_count = std::stoi(argument, &pos);
		if (pos != argument.size()) {
			throw std::invalid_argument("Invalid parameter!");
		}
		if (worker_count < MIN_WORKER_COUNT) {
			throw std::invalid_argument("worker_count must be greater or equal than " + std::to_string(MIN_WORKER_COUNT));
		}
		if (worker_count > MAX_WORKER_COUNT) {
			throw std::invalid_argument("worker_count must be less than or equal " + std::to_string(MAX_WORKER_COUNT));
		}
	}

	return worker_count;
}
int main(int argc, char* argv[]) {
	try {
		int worker_count = ParseWorkerCount(argc, argv);
		SignalFd signal{};
		int signal_fd = signal.GetSignalFd();

		TcpServer server{static_cast<std::size_t>(worker_count), signal_fd};
		Log("Total workers: " + std::to_string(worker_count));

		return server.Run();
	} catch (const std::exception& e) {
		LogFatal(e.what());
		return 1;
	} catch (...) {
		LogFatal("unknown exception");
		return 1;
	}
}