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
#include <string>

// --- Loggers ---
// g_print_logger: stdout, plain %v (SAM/PAF, help, version)
// g_log_logger: stderr or file, plain %v (upstream messages)
// g_debug_logger: stderr or file, timestamped (all AMD-specific: debug/trace/warn/error/gpu_info)
// g_info_logger: stdout, timestamped (AMD info, never routed to file)

static std::shared_ptr<spdlog::logger> g_print_logger;
static std::shared_ptr<spdlog::logger> g_log_logger;
static std::shared_ptr<spdlog::logger> g_debug_logger;
static std::shared_ptr<spdlog::logger> g_info_logger;

static void flush_all() {
    for (auto* lp : {&g_print_logger, &g_log_logger, &g_debug_logger, &g_info_logger})
        if (*lp) (*lp)->flush();
}

extern "C" void mm_log_init(int async_mode, const char* debug_file) {
    try {
        auto print_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();

        // mm_log() and mm_log_debug/trace/warn/error go to stderr or debug_file.
        // Separate sinks because spdlog patterns are per-sink: mm_log needs
        // plain %v while mm_log_debug needs timestamped. When writing to the
        // same file, separate sinks are safe because async mode uses 1 worker
        // thread (init_thread_pool(8192, 1)), serializing all writes.
        std::shared_ptr<spdlog::sinks::sink> log_sink;
        std::shared_ptr<spdlog::sinks::sink> debug_sink;

        if (debug_file) {
            log_sink   = std::make_shared<spdlog::sinks::basic_file_sink_mt>(debug_file, true);
            debug_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(debug_file, false);
        } else {
            log_sink   = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
            debug_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
        }

        // mm_log_info() always goes to stdout (never to debug_file)
        auto info_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();

        // Create either async or sync loggers from a (name, sink) pair.
        if (async_mode)
            spdlog::init_thread_pool(8192, 1);

        auto make_logger = [&](const char* name,
                               const std::shared_ptr<spdlog::sinks::sink>& sink)
                               -> std::shared_ptr<spdlog::logger> {
            if (async_mode)
                return std::make_shared<spdlog::async_logger>(
                    name, sink, spdlog::thread_pool(),
                    spdlog::async_overflow_policy::block);
            return std::make_shared<spdlog::logger>(name, sink);
        };

        g_print_logger = make_logger("print", print_sink);
        g_log_logger   = make_logger("log",   log_sink);
        g_debug_logger = make_logger("debug", debug_sink);
        g_info_logger  = make_logger("info",  info_sink);

        // mm_print() / mm_log(): plain %v, no timestamps
        g_print_logger->set_pattern("%v");
        g_print_logger->set_level(spdlog::level::info);
        g_log_logger->set_pattern("%v");
        g_log_logger->set_level(spdlog::level::info);

        // mm_log_debug/trace/warn/error/gpu_info + mm_log_info: timestamped
        // %t = thread id, used by analyze_stages.py TraceLogParser for per-thread profiling
        static constexpr const char* ts_pattern =
            "[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%t] [%s:%#] %v";
        g_debug_logger->set_pattern(ts_pattern);
#ifdef MM_TRACE
        g_debug_logger->set_level(spdlog::level::trace);
#else
        g_debug_logger->set_level(spdlog::level::debug);
#endif
        g_info_logger->set_pattern(ts_pattern);
        g_info_logger->set_level(spdlog::level::info);

        // When two loggers write to the same file via separate sinks, their
        // independent FILE* buffers can interleave.  Flush after every message
        // so the single async worker drains each buffer before the next write.
        if (debug_file) {
            g_log_logger->flush_on(spdlog::level::trace);
            g_debug_logger->flush_on(spdlog::level::trace);
        }

        spdlog::register_logger(g_print_logger);
        spdlog::register_logger(g_log_logger);
        spdlog::register_logger(g_debug_logger);
        spdlog::register_logger(g_info_logger);

    } catch (const spdlog::spdlog_ex& ex) {
        fprintf(stderr, "Log initialization failed: %s\n", ex.what());
    }
}

extern "C" void mm_log_shutdown(void) {
    flush_all();
    spdlog::shutdown();
    g_print_logger = nullptr;
    g_log_logger = nullptr;
    g_debug_logger = nullptr;
    g_info_logger = nullptr;
}

extern "C" void mm_log_flush(void) {
    flush_all();
}

// Format a printf-style va_list into a std::string without truncation.
// Uses a stack buffer to avoid a second vsnprintf pass for typical messages.
static std::string vformat(const char* fmt, va_list args) {
    char stack_buf[512];
    va_list args_copy;
    va_copy(args_copy, args);
    int n = vsnprintf(stack_buf, sizeof(stack_buf), fmt, args_copy);
    va_end(args_copy);
    if (n < 0) return fmt;  // fallback on encoding error
    if (static_cast<size_t>(n) < sizeof(stack_buf))
        return std::string(stack_buf, static_cast<size_t>(n));
    // Message exceeded stack buffer; allocate size including terminator and reformat.
    std::string result(static_cast<size_t>(n) + 1, '\0');
    vsnprintf(&result[0], static_cast<size_t>(n) + 1, fmt, args);
    result.resize(static_cast<size_t>(n));
    return result;
}

static void log_vprintf(std::shared_ptr<spdlog::logger>& logger,
                       spdlog::level::level_enum level,
                       const char* fmt, va_list args) {
    if (__builtin_expect(logger != nullptr, 1)) {
        if (!logger->should_log(level)) return;
        logger->log(level, vformat(fmt, args));
    } else {
        fprintf(stderr, "%s\n", vformat(fmt, args).c_str());
    }
}

static void log_vprintf_loc(std::shared_ptr<spdlog::logger>& logger,
                           spdlog::source_loc loc,
                           spdlog::level::level_enum level,
                           const char* fmt, va_list args) {
    if (__builtin_expect(logger != nullptr, 1)) {
        if (!logger->should_log(level)) return;
        logger->log(loc, level, vformat(fmt, args));
    } else {
        fprintf(stderr, "%s\n", vformat(fmt, args).c_str());
    }
}

/* ---- mm_print: stdout, no formatting, via spdlog ---- */

extern "C" void mm_print(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    std::string msg = vformat(fmt, args);
    va_end(args);

    if (__builtin_expect(g_print_logger != nullptr, 1)) {
        g_print_logger->log(spdlog::level::info, msg);
    } else {
        fprintf(stdout, "%s\n", msg.c_str());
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
spdlog::logger* mm_get_error_logger() { return g_debug_logger.get(); }
spdlog::logger* mm_get_info_logger()  { return g_info_logger.get(); }

/* ---- AMD-specific formatted loggers (_impl for C callers) ---- */

#define DEFINE_LOG_IMPL(name, logger, lvl)                                     \
    extern "C" void name(const char* file, int line, const char* func,         \
                         const char* fmt, ...) {                               \
        va_list args;                                                          \
        va_start(args, fmt);                                                   \
        log_vprintf_loc(logger, {file, line, func}, spdlog::level::lvl,        \
                        fmt, args);                                            \
        va_end(args);                                                          \
    }

DEFINE_LOG_IMPL(mm_log_debug_impl,    g_debug_logger, debug)
DEFINE_LOG_IMPL(mm_log_trace_impl,    g_debug_logger, trace)
DEFINE_LOG_IMPL(mm_log_info_impl,     g_info_logger,  info)
DEFINE_LOG_IMPL(mm_log_warn_impl,     g_debug_logger, warn)
DEFINE_LOG_IMPL(mm_log_error_impl,    g_debug_logger, err)
DEFINE_LOG_IMPL(mm_gpu_log_info_impl, g_debug_logger, info)

#undef DEFINE_LOG_IMPL

/* ============================================================================
 * Profiler Trace Logging Implementation
 * ============================================================================ */

#ifdef MM_TRACE

#include <chrono>
#include <spdlog/fmt/fmt.h>
#include <string>

// Thread-local trace depth for indentation
static thread_local int g_trace_depth = 0;

static inline uint64_t get_time_ns() {
    auto now = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count();
}

static std::string format_duration(uint64_t ns) {
    if (ns >= 1000000000ULL)
        return fmt::format("{:.3f}s", static_cast<double>(ns) / 1e9);
    if (ns >= 1000000ULL)
        return fmt::format("{:.3f}ms", static_cast<double>(ns) / 1e6);
    if (ns >= 1000ULL)
        return fmt::format("{:.3f}us", static_cast<double>(ns) / 1e3);
    return fmt::format("{}ns", ns);
}

// Emit a trace-level message with indentation via g_debug_logger (or stderr).
template <typename... Args>
static void trace_log(spdlog::source_loc loc, fmt::format_string<Args...> fstr, Args&&... args) {
    auto msg = fmt::format(fstr, std::forward<Args>(args)...);
    if (__builtin_expect(g_debug_logger != nullptr, 1)) {
        g_debug_logger->log(loc, spdlog::level::trace, msg);
    } else {
        fmt::print(stderr, "{}\n", msg);
    }
}

extern "C" uint64_t mm_trace_enter(const char* name, const char* file, int line) {
    std::string indent(static_cast<size_t>(g_trace_depth) * 2, ' ');
    trace_log({file, line, ""}, "{}>> {}", indent, name);

    if (g_trace_depth >= 64) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            if (g_debug_logger)
                g_debug_logger->log(spdlog::level::warn,
                    "Warning: trace depth exceeded 64, timing data may be incorrect");
        }
    }

    g_trace_depth++;
    return get_time_ns();
}

extern "C" void mm_trace_exit(const char* name, const char* file, int line, uint64_t start_time) {
    if (g_trace_depth > 0) g_trace_depth--;
    std::string indent(static_cast<size_t>(g_trace_depth) * 2, ' ');

    if (start_time > 0)
        trace_log({file, line, ""}, "{}<< {} [{}]", indent, name,
                  format_duration(get_time_ns() - start_time));
    else
        trace_log({file, line, ""}, "{}<<", indent);
}

extern "C" void mm_trace_mark_event(const char* name, const char* file, int line) {
    std::string indent(static_cast<size_t>(g_trace_depth) * 2, ' ');
    trace_log({file, line, ""}, "{}-- {}", indent, name);
}

extern "C" void mm_trace_log_msg(const char* file, int line, const char* fmt_str, ...) {
    va_list args;
    va_start(args, fmt_str);
    std::string user_msg = vformat(fmt_str, args);
    va_end(args);
    std::string indent(static_cast<size_t>(g_trace_depth) * 2, ' ');
    trace_log({file, line, ""}, "{}   {}", indent, user_msg);
}

extern "C" int mm_trace_get_depth(void) {
    return g_trace_depth;
}

#endif /* MM_TRACE */