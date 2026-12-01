// functions.h
#ifndef MYUTILS_H // Защита от повторного включения (Include Guards)
#define MYUTILS_H

#include <chrono>
#include <string>

std::string GetTimestamp();
void Log(const std::string& message, int error = -1);
int GetRemainingTimeout(const std::chrono::steady_clock::time_point& deadline);
bool register_socket(int epoll_fd, int fd, uint32_t events);
int set_nonblocking(int fd);

#endif
