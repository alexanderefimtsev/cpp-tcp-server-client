#include "ConnectionManager.hpp"
#include "my_utils.hpp"
#include <cerrno>
#include <unistd.h>

ConnectionManager::ConnectionManager(IEventPoller& poller) : poller_(poller) {}
ConnectionManager::~ConnectionManager() {
	for (auto& [id, conn] : connections_) {
		poller_.Remove(conn.fd);
		close(conn.fd);
	}
}
uint64_t ConnectionManager::Add(int fd) {
	uint64_t id = next_connection_id_++;
	Connection conn{id, fd, EVENT_READ | EVENT_RDHUP,"", ""};
	try {
		connections_.emplace(id, conn);
	} catch (...) {
		close(fd);
		throw;
	}
	if (poller_.Add(conn.fd, conn.interest_events, id) < 0) {
		const int saved_errno = errno;
		connections_.erase(id);
		close(fd);
		errno = saved_errno;
		return 0;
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

	const int result = poller_.Remove(conn.fd);
	const int saved_errno = errno;

	close(conn.fd);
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
	if (poller_.Modify(conn.fd, events, conn.id) < 0) {
		return -1;
	}
	conn.interest_events = events;

	return 0;
}

void ConnectionManager::RemoveWithLog(const std::string& message, uint64_t id, int error) {
	Remove(id);
	Log(message, error);
}