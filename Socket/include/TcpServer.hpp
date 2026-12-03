#pragma once

#include "ConnectionManager.hpp"
#include "EpollPoller.hpp"
#include "ThreadPool.hpp"
#include <cstddef>
class TcpServer {
private:
	int server_fd_ = -1;
	
	EpollPoller poller_;
	ConnectionManager connections_;
	ThreadPool thread_pool_;

	bool PrepareListenSocket();
	bool RegisterDescriptors();

public:
	explicit TcpServer(std::size_t worker_count);
	~TcpServer();

	TcpServer(const TcpServer&) = delete;
	TcpServer& operator=(const TcpServer&) = delete;
	TcpServer(TcpServer&&) = delete;
	TcpServer& operator=(TcpServer&&) = delete;

	int Run();
};