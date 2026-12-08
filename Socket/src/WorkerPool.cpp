
#include "WorkerPool.hpp"
#include "Task.hpp"
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <sys/eventfd.h>
#include <system_error>
#include <unistd.h>
#include <utility> // std::move()

WorkerPool::WorkerPool(std::size_t worker_count) {
	if (worker_count == 0) {
		throw std::invalid_argument("worker_count must be greater than zero");
	}
	workers_.reserve(worker_count);

	event_fd_.reset(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
	if (!event_fd_) {
		const int saved_errno = errno;
		throw std::system_error(saved_errno, std::generic_category(), "eventfd");
	}
	try {
		for (size_t i = 0; i < worker_count; ++i) {
			workers_.emplace_back(&WorkerPool::Worker, this);
		}
		RethrowWorkerError();
	} catch (...) {
		ReleaseWorkerPool();
		throw;
	}
}

WorkerPool::~WorkerPool() { ReleaseWorkerPool(); }

void WorkerPool::ReleaseWorkerPool() {
	{
		std::lock_guard<std::mutex> lock(mutex_);
		stopping_ = true;
		tasks_.clear();
	}
	cv_.notify_all();
	cancel_cv_.notify_all();

	for (auto& th : workers_) {
		if (th.joinable()) {
			th.join();
		}
	}
}
std::size_t WorkerPool::Submit(const Task& task) {
	size_t position = 0;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (worker_error_) {
			std::rethrow_exception(worker_error_);
		}

		if (stopping_) {
			throw std::runtime_error("Pool is stopping.");
		}

		std::size_t free_workers = workers_.size() - active_tasks_.size();
		if (tasks_.size() >= free_workers) {
			position = tasks_.size() - free_workers + 1;
		}
		tasks_.push_back(task);
	}
	cv_.notify_one();

	return position;
}

std::queue<TaskResult> WorkerPool::TakeResults() {
	std::queue<TaskResult> results;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		results_.swap(results);
	}
	return results;
}

int WorkerPool::GetEventFd() const noexcept { return event_fd_.get(); }

void WorkerPool::Worker() {
	try {
		while (true) {
			Task task;
			{
				std::unique_lock<std::mutex> lock(mutex_);
				cv_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });

				if (stopping_) {
					break;
				}

				task = std::move(tasks_.front());
				active_tasks_.emplace(task.connection_id, false);
				tasks_.pop_front();

				bool interrupted = cancel_cv_.wait_for(lock, std::chrono::milliseconds(task.delay_ms), [this, &task] {
					return stopping_ || active_tasks_.at(task.connection_id);
				});
				if (interrupted) {
					active_tasks_.erase(task.connection_id);
					continue;
				}
			}

			// Calculation
			TaskResult result{task.connection_id, static_cast<int64_t>(task.first) * task.second};
			// End of Calculation

			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (stopping_ || active_tasks_.at(task.connection_id)) {
					active_tasks_.erase(task.connection_id);
					continue;
				}
				results_.push(result);
				active_tasks_.erase(task.connection_id);
			}

			int error = NotifyEventLoop();
			if (error != 0) {
				throw std::system_error(error, std::generic_category(), "NotifyEventLoop()");
			}
		}
	} catch (...) {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!worker_error_) {
				worker_error_ = std::current_exception();
			}
			stopping_ = true;
			tasks_.clear();
			active_tasks_.clear();
		}
		NotifyEventLoop();
		cv_.notify_all();
		cancel_cv_.notify_all();
	}
}

int WorkerPool::NotifyEventLoop() noexcept {
	uint64_t value = 1;
	while (true) {
		ssize_t written = write(event_fd_.get(), &value, sizeof(value));
		if (written == -1) {
			const int saved_errno = errno;
			if (saved_errno == EINTR) {
				continue;
			} else if (saved_errno != EAGAIN) {
				return saved_errno;
			}
		} else if (written != static_cast<ssize_t>(sizeof(value))) {
			return EIO;
		}
		return 0;
	}
}

bool WorkerPool::Cancel(uint64_t connection_id) {
	{
		std::lock_guard<std::mutex> lock(mutex_);

		for (auto it = tasks_.begin(); it != tasks_.end(); ++it) {
			if (it->connection_id == connection_id) {
				tasks_.erase(it);
				return true;
			}
		}

		auto task = active_tasks_.find(connection_id);
		if (task == active_tasks_.end()) {
			return false;
		}
		task->second = true;
	}

	cancel_cv_.notify_all();
	return true;
}
void WorkerPool::RethrowWorkerError() {
	std::exception_ptr ex;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		ex = worker_error_;
	}
	if (ex) {
		std::rethrow_exception(ex);
	}
}