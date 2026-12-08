#pragma once
#include "IEventPoller.hpp"
#include "UniqueFd.hpp"
#include <cstdint>
#include <sys/epoll.h>
#include <vector>

class EpollPoller : public IEventPoller {
private:
	UniqueFd epoll_fd_;
	std::vector<epoll_event> epoll_events_;

	static uint32_t ToEpollEvents(uint32_t events);
	static uint32_t FromEpollEvents(uint32_t events);

public:
	explicit EpollPoller(int maxevents = 64);
	~EpollPoller() override = default;

	int Add(int fd, uint32_t events, uint64_t id) override;
	int Modify(int fd, uint32_t events, uint64_t id) override;
	int Remove(int fd) override;
	int Wait(Event* events, int maxevents, int timeout) override;

	EpollPoller(const EpollPoller& other) = delete;
	EpollPoller& operator=(const EpollPoller& other) = delete;
	EpollPoller(EpollPoller&& other) = delete;
	EpollPoller& operator=(EpollPoller&& other) = delete;
};