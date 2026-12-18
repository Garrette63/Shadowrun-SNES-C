/*
 * log.h — lightweight file/stderr logging and crash reporting.
 *
 * Writes timestamped lines to shadowrun.log (or SHADOWRUN_LOG_FILE), mirrors
 * warnings/errors to stderr, and installs fatal-signal handlers that append a
 * crash record plus a native backtrace to the log.
 */
#ifndef SNESRECOMP_LOG_H
#define SNESRECOMP_LOG_H

#include <stdarg.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SnesRecompLogLevel {
    SNESRECOMP_LOG_TRACE = 0,
    SNESRECOMP_LOG_DEBUG,
    SNESRECOMP_LOG_INFO,
    SNESRECOMP_LOG_WARN,
    SNESRECOMP_LOG_ERROR,
    SNESRECOMP_LOG_FATAL
} SnesRecompLogLevel;

/* Initialize logging (idempotent). path == NULL uses SHADOWRUN_LOG_FILE /
 * SMK_LOG_FILE, else "shadowrun.log" in the current directory. */
void snesrecomp_log_init(const char *path);
void snesrecomp_log_shutdown(void);
void snesrecomp_log_flush(void);

void snesrecomp_log_set_level(SnesRecompLogLevel level);
SnesRecompLogLevel snesrecomp_log_get_level(void);

void snesrecomp_log_vwrite(SnesRecompLogLevel level, const char *file,
                           int line, const char *fmt, va_list args);
void snesrecomp_log_write(SnesRecompLogLevel level, const char *file,
                          int line, const char *fmt, ...);
/* Log at FATAL level and abort(). */
void snesrecomp_log_fatal(const char *file, int line, const char *fmt, ...);

#define SR_LOG_TRACE(...) \
    snesrecomp_log_write(SNESRECOMP_LOG_TRACE, __FILE__, __LINE__, __VA_ARGS__)
#define SR_LOG_DEBUG(...) \
    snesrecomp_log_write(SNESRECOMP_LOG_DEBUG, __FILE__, __LINE__, __VA_ARGS__)
#define SR_LOG_INFO(...) \
    snesrecomp_log_write(SNESRECOMP_LOG_INFO, __FILE__, __LINE__, __VA_ARGS__)
#define SR_LOG_WARN(...) \
    snesrecomp_log_write(SNESRECOMP_LOG_WARN, __FILE__, __LINE__, __VA_ARGS__)
#define SR_LOG_ERROR(...) \
    snesrecomp_log_write(SNESRECOMP_LOG_ERROR, __FILE__, __LINE__, __VA_ARGS__)
#define SR_LOG_FATAL(...) \
    snesrecomp_log_fatal(__FILE__, __LINE__, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* SNESRECOMP_LOG_H */
