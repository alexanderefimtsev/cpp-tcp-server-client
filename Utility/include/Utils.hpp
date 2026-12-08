#pragma once

#include <string>

void Log(const std::string& message, int error = -1);
void LogFatal(const char* message) noexcept;
