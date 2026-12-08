#pragma once

#include "Task.hpp"
#include "UniqueFd.hpp"
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
#include <vector>

class WorkerPool {
private:
	std::vector<std::thread> workers_;

	std::deque<Task> tasks_;
	std::queue<TaskResult> results_;

	std::mutex mutex_;
	std::condition_variable cv_;
	std::condition_variable cancel_cv_;
	std::unordered_map<uint64_t, bool> active_tasks_;

	std::exception_ptr worker_error_;

	bool stopping_ = false;

	UniqueFd event_fd_;

	void Worker();
	int NotifyEventLoop() noexcept;

	void ReleaseWorkerPool();

public:
	explicit WorkerPool(std::size_t worker_count);
	~WorkerPool();

	WorkerPool(const WorkerPool&) = delete;
	WorkerPool& operator=(const WorkerPool&) = delete;
	WorkerPool(WorkerPool&&) = delete;
	WorkerPool& operator=(WorkerPool&&) = delete;

	std::size_t Submit(const Task& task);
	std::queue<TaskResult> TakeResults();
	int GetEventFd() const noexcept;
	bool Cancel(uint64_t connection_id);
	void RethrowWorkerError();
};