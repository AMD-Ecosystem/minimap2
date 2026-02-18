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
 * @param debug_file Optional path to file for debug output (NULL for stderr)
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

/**
 * Debug logging - includes timestamp, file, line, function
 * Enabled when any MM_DEBUG_*_VERBOSE flag is defined
 */
#if defined(MM_DEBUG_ALIGN_VERBOSE) || defined(MM_DEBUG_CHAIN_VERBOSE) || defined(MM_DEBUG_SEED_VERBOSE)
#define mm_log_debug(fmt, ...) \
    mm_log_debug_impl(__FILE__, __LINE__, __FUNCTION__, fmt, ##__VA_ARGS__)
void mm_log_debug_impl(const char* file, int line, const char* func, const char* fmt, ...);
#else
#define mm_log_debug(fmt, ...) ((void)0)
#endif

/**
 * Trace logging - includes timestamp, file, line, function
 * Only enabled when mm_dbg_flag & MM_DBG_PRINT_QNAME
 */
#define mm_log_trace(fmt, ...) \
    mm_log_trace_impl(__FILE__, __LINE__, __FUNCTION__, fmt, ##__VA_ARGS__)
void mm_log_trace_impl(const char* file, int line, const char* func, const char* fmt, ...);

/**
 * Info logging - prints to stdout like current behavior
 * Used for mm_verbose >= 3 messages
 */
void mm_log_info(const char* fmt, ...);

/**
 * Warning logging - prints to stderr
 * Used for mm_verbose >= 2 messages
 */
void mm_log_warn(const char* fmt, ...);

/**
 * Error logging - prints to stderr
 * Always enabled
 */
void mm_log_error(const char* fmt, ...);

/**
 * GPU info logging - always writes to debug log file
 * Used for GPU initialization and diagnostic messages
 * Always enabled (not conditional like mm_log_debug)
 */
void mm_gpu_log_info(const char* fmt, ...);

/* ============================================================================
 * Profiler Trace Logging
 * ============================================================================ */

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
static inline uint64_t mm_trace_enter(const char* name, const char* file, int line) {
    (void)name; (void)file; (void)line; return 0;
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
static inline void mm_trace_exit(const char* name, const char* file, int line, uint64_t start_time) {
    (void)name; (void)file; (void)line; (void)start_time;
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
static inline void mm_trace_mark_event(const char* name, const char* file, int line) {
    (void)name; (void)file; (void)line;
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
