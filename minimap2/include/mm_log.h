#ifndef MM_LOG_H
#define MM_LOG_H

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

#ifdef __cplusplus
}
#endif

#endif // MM_LOG_H
