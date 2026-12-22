#include "log.h"
#include "config.h"

#include <cstdarg>
#include <cstdio>

namespace mfx {
namespace {

void vlog_prefixed(const char* level, const char* fmt, va_list ap) {
    char buf[1024];
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    std::fprintf(stderr, "[metalfx-anywhere][%s] %s\n", level, buf);
}

}  // namespace

void log_info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog_prefixed("INFO", fmt, ap);
    va_end(ap);
}

void log_warn(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog_prefixed("WARN", fmt, ap);
    va_end(ap);
}

void log_error(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog_prefixed("ERROR", fmt, ap);
    va_end(ap);
}

void log_debug(const char* fmt, ...) {
    if (!global_config().debug) return;
    va_list ap;
    va_start(ap, fmt);
    vlog_prefixed("DEBUG", fmt, ap);
    va_end(ap);
}

}  // namespace mfx
