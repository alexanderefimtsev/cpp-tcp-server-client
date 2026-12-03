#pragma once

#include "ConnectionManager.hpp"
#include "IEventPoller.hpp"
#include "ThreadPool.hpp"
#include <cstddef>
#include <cstdint>

constexpr int MAX_EVENTS = 64;
constexpr std::size_t MAX_REQUEST_SIZE = 1024;

constexpr uint64_t LISTEN_ID = 0;
constexpr uint64_t THREAD_POOL_ID = 1;

class EventLoop {
private:
	int server_fd_;
	IEventPoller& poller_;
	ConnectionManager& connections_;
	ThreadPool& thread_pool_;

	void HandleAccept();
	void HandleClientEvent(const Event& event);

	void HandleRead(Connection& conn);
	void HandleWrite(Connection& conn);

	bool HandleThreadPoolResults();

	bool PrepareTask(const Connection& conn, Task& task);

public:
	EventLoop(int server_fd, IEventPoller& poller, ConnectionManager& connections, ThreadPool& thread_pool);
	int Run();
};