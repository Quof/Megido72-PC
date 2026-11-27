#pragma once
// Thread-safe logging to a file (and warnings/errors to stderr).
#include <cstdarg>

namespace m72 {

enum class LogLevel { Trace, Info, Warn, Error };

void log_open(const char* path);
void log_close();
void log_set_echo(bool echo_info_to_stderr);
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
void logf(LogLevel level, const char* fmt, ...);
void vlogf(LogLevel level, const char* fmt, va_list ap);

}  // namespace m72

#define LOG_T(...) ::m72::logf(::m72::LogLevel::Trace, __VA_ARGS__)
#define LOG_I(...) ::m72::logf(::m72::LogLevel::Info, __VA_ARGS__)
#define LOG_W(...) ::m72::logf(::m72::LogLevel::Warn, __VA_ARGS__)
#define LOG_E(...) ::m72::logf(::m72::LogLevel::Error, __VA_ARGS__)
