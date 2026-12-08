#pragma once

#include "IEventPoller.hpp"
#include "ServerConstants.hpp"
#include "UniqueFd.hpp"
#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

enum class ConnectionState {
	Reading,
	WaitingResult,
	Writing
};

struct Connection {
	uint64_t id = 0;
	UniqueFd fd;
	uint32_t interest_events = 0;
	std::string read_buffer;
	std::string write_buffer;
	std::size_t bytes_sent = 0;
	ConnectionState state = ConnectionState::Reading;
	std::chrono::steady_clock::time_point read_deadline{};
};

class ConnectionManager {
private:
	IEventPoller& poller_;
	std::unordered_map<uint64_t, Connection> connections_;
	uint64_t next_connection_id_ = CLIENT_ID;

public:
	explicit ConnectionManager(IEventPoller& poller);
	~ConnectionManager();

	uint64_t Add(UniqueFd fd);
	Connection* Find(uint64_t id);
	int Modify(uint64_t id, uint32_t events);
	void Remove(uint64_t id);
	int GetReadWaitTimeout() const;

	std::vector<uint64_t> GetExpiredReadConnections() const;
	void RemoveWithLog(const std::string& message, uint64_t id, int error = -1);

	ConnectionManager(const ConnectionManager&) = delete;
	ConnectionManager(ConnectionManager&&) = delete;
	ConnectionManager& operator=(const ConnectionManager&) = delete;
	ConnectionManager& operator=(ConnectionManager&&) = delete;
};