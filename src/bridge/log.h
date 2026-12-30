#pragma once

#include <cstdarg>

namespace bridge::log
{
void Init(const wchar_t* prefix = L"re4");
void Shutdown();
void Write(const char* level, const char* fmt, ...);
} // namespace bridge::log

#define BRIDGE_LOG_INFO(fmt, ...) ::bridge::log::Write("INFO", fmt, ##__VA_ARGS__)
#define BRIDGE_LOG_WARN(fmt, ...) ::bridge::log::Write("WARN", fmt, ##__VA_ARGS__)
#define BRIDGE_LOG_ERROR(fmt, ...) ::bridge::log::Write("ERROR", fmt, ##__VA_ARGS__)
