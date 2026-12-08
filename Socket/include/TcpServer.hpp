#pragma once

#include "ConnectionManager.hpp"
#include "EpollPoller.hpp"
#include "UniqueFd.hpp"
#include "WorkerPool.hpp"
#include <cstddef>
class TcpServer {
private:
	UniqueFd server_fd_;
	int signal_fd_ = -1;

	EpollPoller poller_;
	ConnectionManager connections_;
	WorkerPool worker_pool_;

	bool PrepareListenSocket();
	bool RegisterDescriptors();

public:
	explicit TcpServer(std::size_t worker_count, int signal_fd);
	~TcpServer() = default;

	TcpServer(const TcpServer&) = delete;
	TcpServer& operator=(const TcpServer&) = delete;
	TcpServer(TcpServer&&) = delete;
	TcpServer& operator=(TcpServer&&) = delete;

	int Run();
};