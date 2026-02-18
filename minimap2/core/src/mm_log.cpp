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

#include "mm_log.h"
#include <spdlog/spdlog.h>
#include <spdlog/async.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <memory>
#include <cstdarg>
#include <cstring>

static std::shared_ptr<spdlog::logger> g_info_logger;   // stdout for info
static std::shared_ptr<spdlog::logger> g_debug_logger;  // stderr with full details
static std::shared_ptr<spdlog::logger> g_error_logger;  // stderr for warnings/errors

// Extract just the filename from full path (inline for performance)
static inline const char* get_filename(const char* path) {
    const char* filename = strrchr(path, '/');
    if (!filename) filename = strrchr(path, '\\');
    return filename ? filename + 1 : path;
}

extern "C" void mm_log_init(int async_mode, const char* debug_file) {
    try {
        if (async_mode) {
            // Initialize thread pool: 8192 items queue, 1 background thread
            spdlog::init_thread_pool(8192, 1);
            
            // Info logger: stdout, simple format (like current prints)
            auto stdout_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
            g_info_logger = std::make_shared<spdlog::async_logger>(
                "info", stdout_sink, spdlog::thread_pool(),
                spdlog::async_overflow_policy::block);
            g_info_logger->set_pattern("%v");  // Just the message
            g_info_logger->set_level(spdlog::level::info);
            
            // Debug/Trace logger: file (if provided) or stderr, detailed format with timestamp
            std::shared_ptr<spdlog::sinks::sink> debug_sink;
            if (debug_file) {
                debug_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(debug_file, true);
            } else {
                debug_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
            }
            g_debug_logger = std::make_shared<spdlog::async_logger>(
                "debug", debug_sink, spdlog::thread_pool(),
                spdlog::async_overflow_policy::block);
            g_debug_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");
#ifdef MM_TRACE
            g_debug_logger->set_level(spdlog::level::trace);
#else
            g_debug_logger->set_level(spdlog::level::debug);
#endif
            
            // Error/Warning logger: stderr, with timestamp and level  
            auto error_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
            g_error_logger = std::make_shared<spdlog::async_logger>(
                "error", error_sink, spdlog::thread_pool(),
                spdlog::async_overflow_policy::block);
            g_error_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");
            g_error_logger->set_level(spdlog::level::warn);
            
        } else {
            // Synchronous mode
            auto stdout_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
            g_info_logger = std::make_shared<spdlog::logger>("info", stdout_sink);
            g_info_logger->set_pattern("%v");
            g_info_logger->set_level(spdlog::level::info);
            
            std::shared_ptr<spdlog::sinks::sink> debug_sink;
            if (debug_file) {
                debug_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(debug_file, true);
            } else {
                debug_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
            }
            g_debug_logger = std::make_shared<spdlog::logger>("debug", debug_sink);
            g_debug_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");
#ifdef MM_TRACE
            g_debug_logger->set_level(spdlog::level::trace);
#else
            g_debug_logger->set_level(spdlog::level::debug);
#endif
            
            auto error_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
            g_error_logger = std::make_shared<spdlog::logger>("error", error_sink);
            g_error_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");
            g_error_logger->set_level(spdlog::level::warn);
        }
        
        // Register loggers
        spdlog::register_logger(g_info_logger);
        spdlog::register_logger(g_debug_logger);
        spdlog::register_logger(g_error_logger);
        
    } catch (const spdlog::spdlog_ex& ex) {
        fprintf(stderr, "Log initialization failed: %s\n", ex.what());
    }
}

extern "C" void mm_log_shutdown(void) {
    if (g_info_logger) g_info_logger->flush();
    if (g_debug_logger) g_debug_logger->flush();
    if (g_error_logger) g_error_logger->flush();
    spdlog::shutdown();
    // Reset loggers to nullptr to prevent use after shutdown
    g_info_logger = nullptr;
    g_debug_logger = nullptr;
    g_error_logger = nullptr;
}

extern "C" void mm_log_flush(void) {
    if (g_info_logger) g_info_logger->flush();
    if (g_debug_logger) g_debug_logger->flush();
    if (g_error_logger) g_error_logger->flush();
}

static void log_vprintf(std::shared_ptr<spdlog::logger>& logger,
                       spdlog::level::level_enum level,
                       const char* fmt, va_list args) {
    char buffer[2048];  // Reduced from 4096 - adequate for most log messages
    int len = vsnprintf(buffer, sizeof(buffer), fmt, args);
    
    // Remove trailing newline if present (spdlog adds it)
    // vsnprintf returns the number of chars that would be written (excluding null)
    if (len > 0 && len < (int)sizeof(buffer) && buffer[len-1] == '\n') {
        buffer[len-1] = '\0';
    }
    
    if (__builtin_expect(logger != nullptr, 1)) {  // Likely path
        logger->log(level, buffer);
    } else {
        fprintf(stderr, "%s\n", buffer);
    }
}

extern "C" void mm_log_debug_impl(const char* file, int line, const char* func, const char* fmt, ...) {
    (void)func;  // Available for future use
    char full_fmt[2048];  // Reduced from 4096 to match log_vprintf
    snprintf(full_fmt, sizeof(full_fmt), "[%s:%d] %s", get_filename(file), line, fmt);
    
    va_list args;
    va_start(args, fmt);
    log_vprintf(g_debug_logger, spdlog::level::debug, full_fmt, args);
    va_end(args);
}

extern "C" void mm_log_trace_impl(const char* file, int line, const char* func, const char* fmt, ...) {
    (void)func;  // Available for future use
    char full_fmt[2048];  // Reduced from 4096 to match log_vprintf
    snprintf(full_fmt, sizeof(full_fmt), "[%s:%d] %s", get_filename(file), line, fmt);
    
    va_list args;
    va_start(args, fmt);
    log_vprintf(g_debug_logger, spdlog::level::trace, full_fmt, args);
    va_end(args);
}

extern "C" void mm_log_info(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf(g_info_logger, spdlog::level::info, fmt, args);
    va_end(args);
}

extern "C" void mm_log_warn(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf(g_error_logger, spdlog::level::warn, fmt, args);
    va_end(args);
}

extern "C" void mm_log_error(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf(g_error_logger, spdlog::level::err, fmt, args);
    va_end(args);
}

extern "C" void mm_gpu_log_info(const char* fmt, ...) {
    // Always log GPU info messages to debug logger (not conditional like mm_log_debug)
    va_list args;
    va_start(args, fmt);
    log_vprintf(g_debug_logger, spdlog::level::info, fmt, args);
    va_end(args);
}

/* ============================================================================
 * Profiler Trace Logging Implementation
 * ============================================================================ */

#ifdef MM_TRACE

#include <chrono>

// Thread-local trace depth for indentation
static thread_local int g_trace_depth = 0;

// Get current time in nanoseconds
static inline uint64_t get_time_ns() {
    auto now = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count();
}

// Format duration for display
static const char* format_duration(uint64_t ns, char* buf, size_t buflen) {
    if (ns >= 1000000000ULL) {
        snprintf(buf, buflen, "%.3fs", (double)ns / 1e9);
    } else if (ns >= 1000000ULL) {
        snprintf(buf, buflen, "%.3fms", (double)ns / 1e6);
    } else if (ns >= 1000ULL) {
        snprintf(buf, buflen, "%.3fus", (double)ns / 1e3);
    } else {
        snprintf(buf, buflen, "%luns", (unsigned long)ns);
    }
    return buf;
}

// Generate indentation string
static void get_indent(char* buf, size_t buflen, int depth) {
    size_t indent_len = (size_t)(depth * 2);
    if (indent_len >= buflen) indent_len = buflen - 1;
    memset(buf, ' ', indent_len);
    buf[indent_len] = '\0';
}

extern "C" uint64_t mm_trace_enter(const char* name, const char* file, int line) {
    char indent[128];
    get_indent(indent, sizeof(indent), g_trace_depth);
    
    char msg[512];
    snprintf(msg, sizeof(msg), "[TRACE] %s>> %s (%s:%d)", indent, name, get_filename(file), line);
    
    if (__builtin_expect(g_debug_logger != nullptr, 1)) {
        g_debug_logger->log(spdlog::level::trace, msg);
    } else {
        fprintf(stderr, "%s\n", msg);
    }
    
    if (g_trace_depth >= 64) {
        // Warn about stack overflow - timing will be incorrect beyond this depth
        static bool warned = false;
        if (!warned) {
            warned = true;
            if (g_debug_logger) {
                g_debug_logger->log(spdlog::level::warn, 
                    "[TRACE] Warning: trace depth exceeded 64, timing data may be incorrect");
            }
        }
    }
    
    g_trace_depth++;
    return get_time_ns();
}

extern "C" void mm_trace_exit(const char* name, const char* file, int line, uint64_t start_time) {
    if (g_trace_depth > 0) g_trace_depth--;
    
    char indent[128];
    get_indent(indent, sizeof(indent), g_trace_depth);
    
    char msg[512];
    if (start_time > 0) {
        uint64_t elapsed_ns = get_time_ns() - start_time;
        char duration_buf[32];
        format_duration(elapsed_ns, duration_buf, sizeof(duration_buf));
        snprintf(msg, sizeof(msg), "[TRACE] %s<< %s [%s] (%s:%d)", 
                 indent, name, duration_buf, get_filename(file), line);
    } else {
        // No timing info - used by MM_PROFILE_RANGE_POP
        snprintf(msg, sizeof(msg), "[TRACE] %s<< (%s:%d)", indent, get_filename(file), line);
    }
    
    if (__builtin_expect(g_debug_logger != nullptr, 1)) {
        g_debug_logger->log(spdlog::level::trace, msg);
    } else {
        fprintf(stderr, "%s\n", msg);
    }
}

extern "C" void mm_trace_mark_event(const char* name, const char* file, int line) {
    char indent[128];
    get_indent(indent, sizeof(indent), g_trace_depth);
    
    char msg[512];
    snprintf(msg, sizeof(msg), "[TRACE] %s-- %s (%s:%d)", indent, name, get_filename(file), line);
    
    if (__builtin_expect(g_debug_logger != nullptr, 1)) {
        g_debug_logger->log(spdlog::level::trace, msg);
    } else {
        fprintf(stderr, "%s\n", msg);
    }
}

extern "C" void mm_trace_log_msg(const char* file, int line, const char* fmt, ...) {
    char indent[128];
    get_indent(indent, sizeof(indent), g_trace_depth);
    
    char user_msg[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(user_msg, sizeof(user_msg), fmt, args);
    va_end(args);
    
    char msg[1536];
    snprintf(msg, sizeof(msg), "[TRACE] %s   %s (%s:%d)", indent, user_msg, get_filename(file), line);
    
    if (__builtin_expect(g_debug_logger != nullptr, 1)) {
        g_debug_logger->log(spdlog::level::trace, msg);
    } else {
        fprintf(stderr, "%s\n", msg);
    }
}

extern "C" int mm_trace_get_depth(void) {
    return g_trace_depth;
}

#endif /* MM_TRACE */