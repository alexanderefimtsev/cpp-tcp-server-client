#pragma once

#include "Task.hpp"
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

class ThreadPool {
private:
	std::vector<std::thread> workers_;

	std::queue<Task> tasks_;
	std::queue<TaskResult> results_;

	std::mutex mutex_;
	std::condition_variable cv_;
	std::size_t active_workers_ = 0;
	bool stopping_ = false;

	int event_fd_ = -1;

	void Worker();
	void NotifyEventLoop();

	void ReleaseThreadPool();
public:
	explicit ThreadPool(std::size_t worker_count);
	~ThreadPool();
	
	ThreadPool(const ThreadPool&) = delete;
	ThreadPool& operator=(const ThreadPool&) = delete;
	ThreadPool(ThreadPool&&) = delete;
	ThreadPool& operator=(ThreadPool&&) = delete;
	
	std::size_t Submit(const Task& task);
	std::queue<TaskResult> TakeResults();
	int GetEventFd() const;
};