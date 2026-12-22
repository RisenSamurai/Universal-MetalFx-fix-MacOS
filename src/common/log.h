#pragma once

namespace mfx {

// Always printed (startup summary, critical warnings, fallback notices).
void log_info(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void log_warn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void log_error(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Only printed when METALFX_DEBUG=1.
void log_debug(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

}  // namespace mfx
