#pragma once

#include "ConnectionManager.hpp"
#include "IEventPoller.hpp"
#include "WorkerPool.hpp"

#include <cstdint>
#include <string>

class EventLoop {
private:
	enum class EventResult {
		Continue,
		Shutdown,
		Error
	};

	int server_fd_;
	int signal_fd_;

	IEventPoller& poller_;
	ConnectionManager& connections_;
	WorkerPool& worker_pool_;

	void HandleAccept();
	void HandleClientEvent(const Event& event);
	EventResult HandleSignal();
	EventResult DispatchEvent(const Event& event);
	void HandleRequest(Connection& conn);

	void HandleRead(Connection& conn);

	void HandleWrite(Connection& conn);
	void FinishWrite(Connection& conn);

	bool HandleWorkerPoolResults();
	void HandleTimeouts();

	bool PrepareTask(const Connection& conn, Task& task);

	void RemoveConnection(uint64_t id, const std::string& message = "", int error = -1);

	bool ModifyOrRemove(uint64_t id, uint32_t events);

public:
	EventLoop(int server_fd, int signal_fd, IEventPoller& poller, ConnectionManager& connections, WorkerPool& worker_pool);
	int Run();
};