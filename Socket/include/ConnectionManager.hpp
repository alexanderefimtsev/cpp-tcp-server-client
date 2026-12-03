#pragma once

#include "IEventPoller.hpp"
#include <cstdint>
#include <string>
#include <unordered_map>

enum class ConnectionState {
	Reading,
	WaitingResult,
	Writing
};

struct Connection {
	uint64_t id = 0;
	int fd = -1;
	uint32_t interest_events = 0;
	std::string read_buffer;
	std::string write_buffer;
	std::size_t bytes_sent = 0;
	ConnectionState state = ConnectionState::Reading;
};

class ConnectionManager {
private:
	IEventPoller& poller_;
	std::unordered_map<uint64_t, Connection> connections_;
	uint64_t next_connection_id_ = 2;

public:
	explicit ConnectionManager(IEventPoller& poller);
	~ConnectionManager();

	uint64_t Add(int fd);
	Connection* Find(uint64_t id);
	int Modify(uint64_t id, uint32_t events);
	void Remove(uint64_t id);

	void RemoveWithLog(const std::string& message, uint64_t id, int error = -1);

	ConnectionManager(const ConnectionManager&) = delete;
	ConnectionManager(ConnectionManager&&) = delete;
	ConnectionManager& operator=(const ConnectionManager&) = delete;
	ConnectionManager& operator=(ConnectionManager&&) = delete;
};