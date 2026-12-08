#include "ConnectionManager.hpp"
#include "IEventPoller.hpp"
#include "ServerConstants.hpp"
#include "UniqueFd.hpp"
#include "Utils.hpp"
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <utility>
#include <vector>

ConnectionManager::ConnectionManager(IEventPoller& poller)
    : poller_(poller) {}
ConnectionManager::~ConnectionManager() {
	for (auto& [id, conn] : connections_) {
		poller_.Remove(conn.fd.get());
	}
}
uint64_t ConnectionManager::Add(UniqueFd fd) {
	uint64_t id = next_connection_id_++;
	Connection conn{id, std::move(fd), EVENT_READ | EVENT_RDHUP, "", ""};
	conn.read_deadline = std::chrono::steady_clock::now() + REQUEST_READ_TIMEOUT;

	auto [it, inserted] = connections_.emplace(id, std::move(conn));
	if (!inserted) {
		errno = EEXIST;
		return 0;
	}
	try {
		if (poller_.Add(it->second.fd.get(), it->second.interest_events, id) < 0) {
			const int saved_errno = errno;
			connections_.erase(it);
			errno = saved_errno;
			return 0;
		}
	} catch (...) {
		connections_.erase(it);
		throw;
	}
	return id;
}
Connection* ConnectionManager::Find(uint64_t id) {
	auto it = connections_.find(id);
	if (it == connections_.end()) {
		return nullptr;
	}
	return &it->second;
}
void ConnectionManager::Remove(uint64_t id) {
	auto it = connections_.find(id);

	if (it == connections_.end()) {
		return;
	}

	Connection& conn = it->second;

	const int result = poller_.Remove(conn.fd.get());
	const int saved_errno = errno;

	connections_.erase(it);

	if (result < 0) {
		Log("poller.Remove()", saved_errno);
	}
}
int ConnectionManager::Modify(uint64_t id, uint32_t events) {
	auto it = connections_.find(id);
	if (it == connections_.end()) {
		errno = ENOENT;
		return -1;
	}

	Connection& conn = it->second;
	if (poller_.Modify(conn.fd.get(), events, conn.id) < 0) {
		return -1;
	}
	conn.interest_events = events;

	return 0;
}

void ConnectionManager::RemoveWithLog(const std::string& message, uint64_t id, int error) {
	Remove(id);
	Log(message, error);
}

int ConnectionManager::GetReadWaitTimeout() const {
	int timeout = -1;
	const auto now = std::chrono::steady_clock::now();

	for (const auto& [id, conn] : connections_) {
		if (conn.state == ConnectionState::Reading) {
			if (conn.read_deadline <= now) {
				return 0;
			}
			const auto remaining = conn.read_deadline - now;
			const int remaining_ms = static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count());
			if (timeout == -1 || remaining_ms < timeout) {
				timeout = remaining_ms;
			}
		}
	}

	return timeout;
}

std::vector<uint64_t> ConnectionManager::GetExpiredReadConnections() const {
	std::vector<uint64_t> expired{};
	const auto now = std::chrono::steady_clock::now();
	for (const auto& [id, conn] : connections_) {
		if (conn.state == ConnectionState::Reading && now >= conn.read_deadline) {
			expired.emplace_back(id);
		}
	}
	return expired;
}