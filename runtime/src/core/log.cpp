#include "core/log.h"

#include <chrono>
#include <cstdio>
#include <mutex>

#include "platform/platform.h"

namespace m72 {

static std::mutex g_log_mutex;
static FILE* g_log = nullptr;
static bool g_echo = false;
static const auto g_t0 = std::chrono::steady_clock::now();

void log_open(const char* path) {
    std::lock_guard lk(g_log_mutex);
    if (g_log) fclose(g_log);
    g_log = platform::fopen_utf8(path, "w");   // UTF-8 path (any folder name)
}

void log_close() {
    std::lock_guard lk(g_log_mutex);
    if (g_log) fclose(g_log);
    g_log = nullptr;
}

void log_set_echo(bool echo) { g_echo = echo; }

void vlogf(LogLevel level, const char* fmt, va_list ap) {
    char buf[4096];
    vsnprintf(buf, sizeof buf, fmt, ap);
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count();
    static const char* tags[] = {"T", "I", "W", "E"};
    std::lock_guard lk(g_log_mutex);
    if (g_log) {
        fprintf(g_log, "[%9.3f %s] %s\n", t, tags[static_cast<int>(level)], buf);
        if (level >= LogLevel::Info) fflush(g_log);
    }
    if (level >= LogLevel::Warn || (g_echo && level == LogLevel::Info) || !g_log)
        fprintf(stderr, "[%9.3f %s] %s\n", t, tags[static_cast<int>(level)], buf);
}

void logf(LogLevel level, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlogf(level, fmt, ap);
    va_end(ap);
}

}  // namespace m72
