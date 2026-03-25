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

// --- Loggers ---
// g_print_logger: stdout output (SAM/PAF, help, version). No formatting, pattern "%v".
// g_log_logger: upstream stderr messages (or debug_file). No formatting, pattern "%v".
// g_debug_logger: AMD-specific debug/trace with timestamps.
// g_error_logger: AMD-specific warn/error with timestamps.

static std::shared_ptr<spdlog::logger> g_print_logger;  // mm_print(): stdout, no formatting
static std::shared_ptr<spdlog::logger> g_log_logger;    // mm_log(): stderr or debug_file, no formatting
static std::shared_ptr<spdlog::logger> g_debug_logger;  // mm_log_debug/trace(): stderr or debug_file, timestamped
static std::shared_ptr<spdlog::logger> g_error_logger;  // mm_log_warn/error(): stderr or debug_file, timestamped
static std::shared_ptr<spdlog::logger> g_info_logger;   // mm_log_info(): always stdout, timestamped

extern "C" void mm_log_init(int async_mode, const char* debug_file) {
    try {
        // Determine the sink shared by mm_log() and mm_log_[info,debug,error,...]:
        // stderr by default, or debug_file if provided.
        // mm_print() always goes to stdout (SAM/PAF data, help, version)
        auto print_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();

        // mm_log() and mm_log_[info,debug,error,...] go to stderr or debug_file
        std::shared_ptr<spdlog::sinks::sink> log_sink;
        std::shared_ptr<spdlog::sinks::sink> debug_sink;
        std::shared_ptr<spdlog::sinks::sink> error_sink;

        if (debug_file) {
            auto file_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(debug_file, true);
            log_sink = file_sink;
            debug_sink = file_sink;
            error_sink = file_sink;
        } else {
            log_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
            debug_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
            error_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
        }

        // mm_log_info() always goes to stdout (never to debug_file)
        auto info_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();

        if (async_mode) {
            spdlog::init_thread_pool(8192, 1);

            g_print_logger = std::make_shared<spdlog::async_logger>(
                "print", print_sink, spdlog::thread_pool(),
                spdlog::async_overflow_policy::block);

            g_log_logger = std::make_shared<spdlog::async_logger>(
                "log", log_sink, spdlog::thread_pool(),
                spdlog::async_overflow_policy::block);

            g_debug_logger = std::make_shared<spdlog::async_logger>(
                "debug", debug_sink, spdlog::thread_pool(),
                spdlog::async_overflow_policy::block);

            g_error_logger = std::make_shared<spdlog::async_logger>(
                "error", error_sink, spdlog::thread_pool(),
                spdlog::async_overflow_policy::block);

            g_info_logger = std::make_shared<spdlog::async_logger>(
                "info", info_sink, spdlog::thread_pool(),
                spdlog::async_overflow_policy::block);
        } else {
            g_print_logger = std::make_shared<spdlog::logger>("print", print_sink);
            g_log_logger = std::make_shared<spdlog::logger>("log", log_sink);
            g_debug_logger = std::make_shared<spdlog::logger>("debug", debug_sink);
            g_error_logger = std::make_shared<spdlog::logger>("error", error_sink);
            g_info_logger = std::make_shared<spdlog::logger>("info", info_sink);
        }

        // mm_print(): no formatting, just the message (stdout)
        g_print_logger->set_pattern("%v");
        g_print_logger->set_level(spdlog::level::info);

        // mm_log(): no formatting, just the message (matches upstream fprintf(stderr,...))
        g_log_logger->set_pattern("%v");
        g_log_logger->set_level(spdlog::level::info);

        // mm_log_debug/trace(): timestamped, with source location
        g_debug_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%s:%#] %v");
#ifdef MM_TRACE
        g_debug_logger->set_level(spdlog::level::trace);
#else
        g_debug_logger->set_level(spdlog::level::debug);
#endif

        // mm_log_warn/error(): timestamped, with source location
        g_error_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%s:%#] %v");
        g_error_logger->set_level(spdlog::level::info);

        // mm_log_info(): timestamped, stdout, with source location
        g_info_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%s:%#] %v");
        g_info_logger->set_level(spdlog::level::info);

        spdlog::register_logger(g_print_logger);
        spdlog::register_logger(g_log_logger);
        spdlog::register_logger(g_debug_logger);
        spdlog::register_logger(g_error_logger);
        spdlog::register_logger(g_info_logger);

    } catch (const spdlog::spdlog_ex& ex) {
        fprintf(stderr, "Log initialization failed: %s\n", ex.what());
    }
}

extern "C" void mm_log_shutdown(void) {
    if (g_print_logger) g_print_logger->flush();
    if (g_log_logger) g_log_logger->flush();
    if (g_debug_logger) g_debug_logger->flush();
    if (g_error_logger) g_error_logger->flush();
    if (g_info_logger) g_info_logger->flush();
    spdlog::shutdown();
    g_print_logger = nullptr;
    g_log_logger = nullptr;
    g_debug_logger = nullptr;
    g_error_logger = nullptr;
    g_info_logger = nullptr;
}

extern "C" void mm_log_flush(void) {
    if (g_print_logger) g_print_logger->flush();
    if (g_log_logger) g_log_logger->flush();
    if (g_debug_logger) g_debug_logger->flush();
    if (g_error_logger) g_error_logger->flush();
    if (g_info_logger) g_info_logger->flush();
}

static void log_vprintf(std::shared_ptr<spdlog::logger>& logger,
                       spdlog::level::level_enum level,
                       const char* fmt, va_list args) {
    char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), fmt, args);

    if (__builtin_expect(logger != nullptr, 1)) {
        logger->log(level, buffer);
    } else {
        fprintf(stderr, "%s\n", buffer);
    }
}

static void log_vprintf_loc(std::shared_ptr<spdlog::logger>& logger,
                           spdlog::source_loc loc,
                           spdlog::level::level_enum level,
                           const char* fmt, va_list args) {
    char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), fmt, args);

    if (__builtin_expect(logger != nullptr, 1)) {
        logger->log(loc, level, buffer);
    } else {
        fprintf(stderr, "%s\n", buffer);
    }
}

/* ---- mm_print: stdout, no formatting, via spdlog ---- */

extern "C" void mm_print(const char* fmt, ...) {
    char buffer[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    if (__builtin_expect(g_print_logger != nullptr, 1)) {
        g_print_logger->log(spdlog::level::info, buffer);
    } else {
        fprintf(stdout, "%s\n", buffer);
    }
}

/* ---- mm_log: stderr (or debug_file), no formatting ---- */

extern "C" void mm_log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf(g_log_logger, spdlog::level::info, fmt, args);
    va_end(args);
}

/* ---- Logger accessors for C++ callers ---- */

spdlog::logger* mm_get_debug_logger() { return g_debug_logger.get(); }
spdlog::logger* mm_get_error_logger() { return g_error_logger.get(); }
spdlog::logger* mm_get_info_logger()  { return g_info_logger.get(); }

/* ---- AMD-specific formatted loggers (_impl for C callers) ---- */

extern "C" void mm_log_debug_impl(const char* file, int line, const char* func, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf_loc(g_debug_logger, spdlog::source_loc{file, line, func}, spdlog::level::debug, fmt, args);
    va_end(args);
}

extern "C" void mm_log_trace_impl(const char* file, int line, const char* func, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf_loc(g_debug_logger, spdlog::source_loc{file, line, func}, spdlog::level::trace, fmt, args);
    va_end(args);
}

extern "C" void mm_log_info_impl(const char* file, int line, const char* func, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf_loc(g_info_logger, spdlog::source_loc{file, line, func}, spdlog::level::info, fmt, args);
    va_end(args);
}

extern "C" void mm_log_warn_impl(const char* file, int line, const char* func, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf_loc(g_error_logger, spdlog::source_loc{file, line, func}, spdlog::level::warn, fmt, args);
    va_end(args);
}

extern "C" void mm_log_error_impl(const char* file, int line, const char* func, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf_loc(g_error_logger, spdlog::source_loc{file, line, func}, spdlog::level::err, fmt, args);
    va_end(args);
}

extern "C" void mm_gpu_log_info_impl(const char* file, int line, const char* func, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    log_vprintf_loc(g_debug_logger, spdlog::source_loc{file, line, func}, spdlog::level::info, fmt, args);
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