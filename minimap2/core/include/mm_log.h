// MIT License
//
// Copyright (c) 2023-2025 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#ifndef MM_LOG_H
#define MM_LOG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize logging system
 * @param async_mode 1 for async logging (recommended), 0 for synchronous
 * @param debug_file Optional path to file for debug/log output (NULL for stderr).
 *                   When set, mm_log() and mm_log_[debug,trace,warn,error] write to this file.
 *                   mm_log_info() always writes to stdout regardless of this setting.
 */
void mm_log_init(int async_mode, const char* debug_file);

/**
 * Shutdown logging system and flush all buffers
 */
void mm_log_shutdown(void);

/**
 * Flush all pending log messages
 */
void mm_log_flush(void);

/* ---- stdout print (no formatting) ---- */

/**
 * Print to stdout without any formatting - for SAM/PAF output, version, help text.
 * Matches upstream minimap2 puts()/printf()/fprintf(stdout,...) behavior.
 * Newline is appended automatically; do not add trailing \n in format strings.
 * Uses printf-style format strings (%d, %s, etc.) since it's called from C code.
 */
void mm_print(const char* fmt, ...);

/* ---- stderr / debug_file log (no formatting) ---- */

/**
 * Log to stderr (or debug_file if given) without formatting.
 * Replacement for upstream fprintf(stderr, ...) status messages like [M::...].
 * Newline is appended automatically; do not add trailing \n in format strings.
 * Uses printf-style format strings (%d, %s, etc.) since it's called from C code.
 */
void mm_log(const char* fmt, ...);

/* ---- AMD-specific formatted loggers ---- */
/*
 * All formatted loggers include timestamp, source location (file:line).
 * Newline is appended automatically; do not add trailing \n.
 *
 * In C++ (.cpp/.cu/.cuh): uses spdlog/fmt natively with {} placeholders.
 *   Example: mm_log_error("GPU error: {}", hipGetErrorString(err));
 *
 * In C (.c): uses printf-style format strings via _impl functions.
 *   Example: mm_log_error("GPU error: %s", hipGetErrorString(err));
 */

/* _impl functions for C callers (printf-style) — always available */
void mm_log_debug_impl(const char* file, int line, const char* func, const char* fmt, ...);
void mm_log_trace_impl(const char* file, int line, const char* func, const char* fmt, ...);
void mm_log_info_impl(const char* file, int line, const char* func, const char* fmt, ...);
void mm_log_warn_impl(const char* file, int line, const char* func, const char* fmt, ...);
void mm_log_error_impl(const char* file, int line, const char* func, const char* fmt, ...);
void mm_gpu_log_info_impl(const char* file, int line, const char* func, const char* fmt, ...);

#ifdef __cplusplus
} /* extern "C" */

/* ---- C++ path: call spdlog directly with fmt-style {} formatting ---- */
#include <spdlog/logger.h>

spdlog::logger* mm_get_debug_logger();
spdlog::logger* mm_get_error_logger();
spdlog::logger* mm_get_info_logger();

#define mm_log_debug(...) \
	do { \
		auto* _lg = mm_get_debug_logger(); \
		if (_lg) _lg->log(spdlog::source_loc{__FILE__, __LINE__, static_cast<const char*>(__FUNCTION__)}, spdlog::level::debug, __VA_ARGS__); \
	} while (0)

#define mm_log_trace(...) \
	do { \
		auto* _lg = mm_get_debug_logger(); \
		if (_lg) _lg->log(spdlog::source_loc{__FILE__, __LINE__, static_cast<const char*>(__FUNCTION__)}, spdlog::level::trace, __VA_ARGS__); \
	} while (0)

#define mm_log_info(...) \
	do { \
		auto* _lg = mm_get_info_logger(); \
		if (_lg) _lg->log(spdlog::source_loc{__FILE__, __LINE__, static_cast<const char*>(__FUNCTION__)}, spdlog::level::info, __VA_ARGS__); \
	} while (0)

#define mm_log_warn(...) \
	do { \
		auto* _lg = mm_get_error_logger(); \
		if (_lg) _lg->log(spdlog::source_loc{__FILE__, __LINE__, static_cast<const char*>(__FUNCTION__)}, spdlog::level::warn, __VA_ARGS__); \
	} while (0)

#define mm_log_error(...) \
	do { \
		auto* _lg = mm_get_error_logger(); \
		if (_lg) _lg->log(spdlog::source_loc{__FILE__, __LINE__, static_cast<const char*>(__FUNCTION__)}, spdlog::level::err, __VA_ARGS__); \
	} while (0)

#define mm_gpu_log_info(...) \
	do { \
		auto* _lg = mm_get_debug_logger(); \
		if (_lg) _lg->log(spdlog::source_loc{__FILE__, __LINE__, static_cast<const char*>(__FUNCTION__)}, spdlog::level::info, __VA_ARGS__); \
	} while (0)

#else
/* ---- C path: printf-style through _impl functions ---- */

#define mm_log_debug(fmt, ...) \
	mm_log_debug_impl(__FILE__, __LINE__, __FUNCTION__, fmt, ##__VA_ARGS__)
#define mm_log_trace(fmt, ...) \
	mm_log_trace_impl(__FILE__, __LINE__, __FUNCTION__, fmt, ##__VA_ARGS__)
#define mm_log_info(fmt, ...) \
	mm_log_info_impl(__FILE__, __LINE__, __FUNCTION__, fmt, ##__VA_ARGS__)
#define mm_log_warn(fmt, ...) \
	mm_log_warn_impl(__FILE__, __LINE__, __FUNCTION__, fmt, ##__VA_ARGS__)
#define mm_log_error(fmt, ...) \
	mm_log_error_impl(__FILE__, __LINE__, __FUNCTION__, fmt, ##__VA_ARGS__)
#define mm_gpu_log_info(fmt, ...) \
	mm_gpu_log_info_impl(__FILE__, __LINE__, __FUNCTION__, fmt, ##__VA_ARGS__)

#endif /* __cplusplus */

/* ============================================================================
 * Profiler Trace Logging
 * ============================================================================ */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Trace enter - log function/region entry with timing
 * @param name Name of the function/region
 * @param file Source file
 * @param line Line number
 * @return Timestamp (nanoseconds) for duration calculation
 */
#ifdef MM_TRACE
uint64_t mm_trace_enter(const char* name, const char* file, int line);
#else
static inline uint64_t mm_trace_enter(const char* name, const char* file, int line)
{
	(void)name;
	(void)file;
	(void)line;
	return 0;
}
#endif

/**
 * Trace exit - log function/region exit with duration
 * @param name Name of the function/region
 * @param file Source file
 * @param line Line number
 * @param start_time Timestamp from mm_trace_enter
 */
#ifdef MM_TRACE
void mm_trace_exit(const char* name, const char* file, int line, uint64_t start_time);
#else
static inline void mm_trace_exit(const char* name, const char* file, int line, uint64_t start_time)
{
	(void)name;
	(void)file;
	(void)line;
	(void)start_time;
}
#endif

/**
 * Trace mark - log an instant event
 * @param name Name of the marker
 * @param file Source file
 * @param line Line number
 */
#ifdef MM_TRACE
void mm_trace_mark_event(const char* name, const char* file, int line);
#else
static inline void mm_trace_mark_event(const char* name, const char* file, int line)
{
	(void)name;
	(void)file;
	(void)line;
}
#endif

/**
 * Trace log - log a message at current trace depth
 * @param file Source file
 * @param line Line number
 * @param fmt Format string
 */
#ifdef MM_TRACE
void mm_trace_log_msg(const char* file, int line, const char* fmt, ...);
#else
#define mm_trace_log_msg(file, line, fmt, ...) ((void)0)
#endif

/**
 * Get current trace depth (for indentation)
 */
#ifdef MM_TRACE
int mm_trace_get_depth(void);
#else
static inline int mm_trace_get_depth(void) { return 0; }
#endif

#ifdef __cplusplus
}
#endif

#endif // MM_LOG_H
