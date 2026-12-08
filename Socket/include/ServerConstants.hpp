#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>

// Network
inline constexpr std::uint16_t SERVER_PORT = 8080;
inline constexpr int LISTEN_BACKLOG = 128;

// Work threads
inline constexpr int DEFAULT_WORKER_COUNT = 3;
inline constexpr int MIN_WORKER_COUNT = 1;
inline constexpr int MAX_WORKER_COUNT = 100;

// Events
inline constexpr int MAX_EVENTS = 64;
inline constexpr int MAX_EPOLL_TIMEOUT_MS = 1000;

// Client's query
inline constexpr std::size_t MAX_REQUEST_SIZE = 1024;
inline constexpr std::chrono::seconds REQUEST_READ_TIMEOUT(3);

// Identificators
inline constexpr uint64_t LISTEN_ID = 0;
inline constexpr uint64_t WORKER_POOL_ID = 1;
inline constexpr uint64_t SIGNAL_ID = 2;
inline constexpr uint64_t CLIENT_ID = 3;

// Network
static_assert(SERVER_PORT > 0 && SERVER_PORT <= 65535, "Invalid server port");
static_assert(LISTEN_BACKLOG > 0, "Listen backlog must be positive");

// Work threads
static_assert(MIN_WORKER_COUNT > 0, "Minimum worker count must be positive");
static_assert(MAX_WORKER_COUNT >= MIN_WORKER_COUNT, "Invalid worker count range");
static_assert(DEFAULT_WORKER_COUNT >= MIN_WORKER_COUNT && DEFAULT_WORKER_COUNT <= MAX_WORKER_COUNT, "Default worker count is out of range");

// Events
static_assert(MAX_EVENTS > 0, "Maximum event count must be positive");
static_assert(MAX_EPOLL_TIMEOUT_MS > 0, "Epoll timeout must be positive");

// Client requests
static_assert(MAX_REQUEST_SIZE > 0, "Maximum request size must be positive");
static_assert(REQUEST_READ_TIMEOUT.count() > 0, "Request read timeout must be positive");

// Identifiers
static_assert(LISTEN_ID != WORKER_POOL_ID && LISTEN_ID != SIGNAL_ID && WORKER_POOL_ID != SIGNAL_ID, "Reserved identifiers must be unique");

static_assert(CLIENT_ID > LISTEN_ID && CLIENT_ID > WORKER_POOL_ID && CLIENT_ID > SIGNAL_ID, "Client identifier overlaps reserved identifiers");
