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
            g_debug_logger->set_level(spdlog::level::debug);
            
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
            g_debug_logger->set_level(spdlog::level::debug);
            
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
