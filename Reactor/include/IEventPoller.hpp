#pragma once

#include <cstdint>

enum EventFlags : uint32_t {
	EVENT_READ = 1u << 0,
	EVENT_WRITE = 1u << 1,
	EVENT_ERROR = 1u << 2,
	EVENT_HUP = 1u << 3,
	EVENT_RDHUP = 1u << 4
};

struct Event {
	uint64_t id;
	uint32_t events;
};

class IEventPoller {
public:
	virtual int Add(int fd, uint32_t events, uint64_t id) = 0;
	virtual int Modify(int fd, uint32_t events, uint64_t id) = 0;
	virtual int Remove(int fd) = 0;

	virtual int Wait(Event* events, int maxevents, int timeout) = 0;

	virtual ~IEventPoller() = default;
};
