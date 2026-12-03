#pragma once

#include <cstdint>

struct Task {
	uint64_t connection_id;
	int first;
	int second;
	int delay_ms;
};

struct TaskResult {
	uint64_t connection_id;
	int64_t result;
};