#include "EpollPoller.hpp"
#include <algorithm>
#include <cerrno>
#include <stdexcept>
#include <sys/epoll.h>
#include <system_error>
#include <unistd.h>


uint32_t EpollPoller::ToEpollEvents(uint32_t events) {
	uint32_t rc = 0;
	if (events & EVENT_READ)
		rc |= EPOLLIN;
	if (events & EVENT_WRITE)
		rc |= EPOLLOUT;
	if (events & EVENT_ERROR)
		rc |= EPOLLERR;
	if (events & EVENT_HUP)
		rc |= EPOLLHUP;
	if (events & EVENT_RDHUP)
		rc |= EPOLLRDHUP;
	return rc;
}

uint32_t EpollPoller::FromEpollEvents(uint32_t events) {
	uint32_t rc = 0;
	if (events & EPOLLIN)
		rc |= EVENT_READ;
	if (events & EPOLLOUT)
		rc |= EVENT_WRITE;
	if (events & EPOLLERR)
		rc |= EVENT_ERROR;
	if (events & EPOLLHUP)
		rc |= EVENT_HUP;
	if (events & EPOLLRDHUP)
		rc |= EVENT_RDHUP;
	return rc;
}

EpollPoller::EpollPoller(int maxevents) {
	if (maxevents <= 0)
		throw std::invalid_argument("Invalid maxevents");

	epoll_events_.resize(maxevents);
	epoll_fd = epoll_create1(EPOLL_CLOEXEC);
	if (epoll_fd == -1)
		throw std::system_error(errno, std::generic_category(), "epoll_create1");
}

EpollPoller::~EpollPoller() {
	if (epoll_fd >= 0) {
		close(epoll_fd);
		epoll_fd = -1;
	}
}

int EpollPoller::Add(int fd, uint32_t events, uint64_t id) {
	epoll_event ev{};
	ev.events = ToEpollEvents(events);
	ev.data.u64 = id;

	return epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &ev);
}

int EpollPoller::Modify(int fd, uint32_t events, uint64_t id) {
	epoll_event ev{};
	ev.events = ToEpollEvents(events);
	ev.data.u64 = id;
	return epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
}

int EpollPoller::Remove(int fd) {
	return epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, nullptr);
}

int EpollPoller::Wait(Event* events, int maxevents, int timeout) {
	if (maxevents < 1 || events == nullptr) {
		errno = EINVAL;
		return -1;
	}
	int event_count = std::min(maxevents, static_cast<int>(epoll_events_.size()));
	int nfds = epoll_wait(epoll_fd, epoll_events_.data(), event_count, timeout);
	if (nfds > 0) {
		for (int i = 0; i < nfds; ++i) {
			Event& event = events[i];
			event.id = epoll_events_[i].data.u64;
			event.events = FromEpollEvents(epoll_events_[i].events);
        }
    }
	return nfds;
}