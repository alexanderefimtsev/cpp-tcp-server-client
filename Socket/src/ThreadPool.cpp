
#include "ThreadPool.hpp"
#include "my_utils.hpp"
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <sys/eventfd.h>
#include <sys/types.h>
#include <system_error>
#include <unistd.h>
#include <utility> // std::move()

ThreadPool::ThreadPool(std::size_t worker_count) {
	if (worker_count < 1) {
		throw std::invalid_argument("worker_count must be greater than 0");
	}

	workers_.reserve(worker_count);

	event_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (event_fd_ == -1) {
		throw std::system_error(errno, std::generic_category(), "eventfd");
	}
	try {
		for (size_t i = 0; i < worker_count; ++i) {
			workers_.emplace_back(&ThreadPool::Worker, this);
		}
	} catch (...) {
		ReleaseThreadPool();
		throw;
	}
}

ThreadPool::~ThreadPool() { ReleaseThreadPool(); }

void ThreadPool::ReleaseThreadPool() {
	{
		std::lock_guard<std::mutex> lock(mutex_);
		stopping_ = true;
	}
	cv_.notify_all();
	for (auto& th : workers_) {
		if (th.joinable()) {
			th.join();
		}
	}
	if (event_fd_ > -1) {
		close(event_fd_);
		event_fd_ = -1;
	}
}
std::size_t ThreadPool::Submit(const Task& task) {
	size_t position = 0;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (stopping_) {
			throw std::runtime_error("Pool is stopping.");
		}
		std::size_t free_workers = workers_.size() - active_workers_;
		if (tasks_.size() >= free_workers) {
			position = tasks_.size() - free_workers + 1;
		}
		tasks_.push(task);
	}
	cv_.notify_one();

	return position;
}

std::queue<TaskResult> ThreadPool::TakeResults() {
	std::queue<TaskResult> results;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		results_.swap(results);
	}
	return results;
}

int ThreadPool::GetEventFd() const { return event_fd_; }

void ThreadPool::Worker() {
	while (true) {
		Task task;
		{
			std::unique_lock<std::mutex> lock(mutex_);
			cv_.wait(lock, [this] { return (stopping_ || !tasks_.empty()); });
			if (tasks_.empty() && stopping_) {
				break;
			}

			task = std::move(tasks_.front());
			tasks_.pop();
			++active_workers_;
		}

		// Calculation
		std::this_thread::sleep_for(std::chrono::milliseconds(task.delay_ms));
		TaskResult result{task.connection_id, static_cast<int64_t>(task.first) * task.second};
		// End of Calculation

		{
			std::lock_guard<std::mutex> lock(mutex_);
			results_.push(result);
			--active_workers_;
		}
		NotifyEventLoop();
	}
}

void ThreadPool::NotifyEventLoop() {
	uint64_t value = 1;
	while (true) {
		ssize_t written = write(event_fd_, &value, sizeof(value));
		if (written == -1) {
			if (errno == EINTR) {
				continue;
			} else if (errno != EAGAIN) {
				int savederr = errno;
				Log("ThreadPool::NotifyEventLoop()", savederr);
			}
		}
		return;
	}
}
