/*
 * log.c — lightweight timestamped file logging and fatal-signal crash reports.
 */
#if !defined(_WIN32)
#define _GNU_SOURCE
#endif

#include "snesrecomp/log.h"

#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#if defined(__GLIBC__) || defined(__APPLE__)
#include <execinfo.h>
#endif

#define LOG_PATH_MAX 1024

static FILE *s_log_file = NULL;
static int s_log_fd = -1;
static bool s_log_initialized = false;
static bool s_log_console_all = false;
static SnesRecompLogLevel s_log_level = SNESRECOMP_LOG_INFO;
static char s_log_path[LOG_PATH_MAX] = "shadowrun.log";
static atomic_flag s_log_lock = ATOMIC_FLAG_INIT;
static volatile sig_atomic_t s_log_crashing = 0;

static const char *log_level_name(SnesRecompLogLevel level) {
    switch (level) {
        case SNESRECOMP_LOG_TRACE: return "TRACE";
        case SNESRECOMP_LOG_DEBUG: return "DEBUG";
        case SNESRECOMP_LOG_INFO:  return "INFO";
        case SNESRECOMP_LOG_WARN:  return "WARN";
        case SNESRECOMP_LOG_ERROR: return "ERROR";
        case SNESRECOMP_LOG_FATAL: return "FATAL";
        default:                   return "?";
    }
}

static bool log_streq_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static SnesRecompLogLevel log_parse_level(const char *s) {
    if (!s || !*s) return SNESRECOMP_LOG_INFO;
    if (log_streq_ci(s, "trace") || !strcmp(s, "0")) return SNESRECOMP_LOG_TRACE;
    if (log_streq_ci(s, "debug") || !strcmp(s, "1")) return SNESRECOMP_LOG_DEBUG;
    if (log_streq_ci(s, "info")  || !strcmp(s, "2")) return SNESRECOMP_LOG_INFO;
    if (log_streq_ci(s, "warn")  || log_streq_ci(s, "warning") || !strcmp(s, "3"))
        return SNESRECOMP_LOG_WARN;
    if (log_streq_ci(s, "error") || !strcmp(s, "4")) return SNESRECOMP_LOG_ERROR;
    if (log_streq_ci(s, "fatal") || !strcmp(s, "5")) return SNESRECOMP_LOG_FATAL;
    return SNESRECOMP_LOG_INFO;
}

static void log_lock(void) {
    while (atomic_flag_test_and_set_explicit(&s_log_lock, memory_order_acquire)) {
        /* spin — logging is infrequent */
    }
}

static void log_unlock(void) {
    atomic_flag_clear_explicit(&s_log_lock, memory_order_release);
}

static void log_open_file(void) {
    s_log_file = fopen(s_log_path, "a");
    if (s_log_file) {
        setvbuf(s_log_file, NULL, _IOLBF, 0);
        s_log_fd = fileno(s_log_file);
    } else {
        s_log_fd = -1;
    }
}

/* ---- Crash report helpers (async-signal-safe subset) ---- */

static void raw_write_all(int fd, const char *s) {
    if (fd < 0 || !s) return;
    size_t n = strlen(s);
    while (n > 0) {
#if defined(_WIN32)
        int w = _write(fd, s, (unsigned)n);
#else
        ssize_t w = write(fd, s, n);
#endif
        if (w <= 0) break;
        s += w;
        n -= (size_t)w;
    }
}

static char *raw_append(char *p, char *end, const char *s) {
    while (*s && p < end) *p++ = *s++;
    return p;
}

static char *raw_append_uint(char *p, char *end, unsigned int v) {
    char tmp[16];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v && n < (int)sizeof(tmp));
    while (n > 0 && p < end) *p++ = tmp[--n];
    return p;
}

static char *raw_append_hex(char *p, char *end, uintptr_t v) {
    static const char hex[] = "0123456789ABCDEF";
    char tmp[2 * sizeof(uintptr_t) + 1];
    int n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v && n < (int)sizeof(tmp)) {
        tmp[n++] = hex[v & 0xFu];
        v >>= 4;
    }
    while (n > 0 && p < end) *p++ = tmp[--n];
    return p;
}

static const char *signal_name_str(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV";
        case SIGABRT: return "SIGABRT";
        case SIGFPE:  return "SIGFPE";
        case SIGILL:  return "SIGILL";
#if defined(SIGBUS)
        case SIGBUS:  return "SIGBUS";
#endif
        default:      return "SIGNAL";
    }
}

static void log_copy_crash_section(int fd, int sig, const void *fault_addr) {
    char buf[512];
    char *end = buf + sizeof(buf) - 1;
    char *p = buf;
    p = raw_append(p, end, "=== CRASH: signal ");
    p = raw_append_uint(p, end, (unsigned)sig);
    p = raw_append(p, end, " (");
    p = raw_append(p, end, signal_name_str(sig));
    p = raw_append(p, end, ")");
    bool show_addr = fault_addr != NULL || sig == SIGSEGV || sig == SIGFPE ||
                     sig == SIGILL;
#if defined(SIGBUS)
    if (sig == SIGBUS) show_addr = true;
#endif
    if (show_addr) {
        p = raw_append(p, end, " addr=");
        p = raw_append_hex(p, end, fault_addr ? (uintptr_t)fault_addr : 0);
    }
    p = raw_append(p, end, " ===\n");
    *p = '\0';
    raw_write_all(fd, buf);
}

#if !defined(_WIN32)
static void log_crash_signal(int sig, siginfo_t *info, void *ctx) {
    (void)ctx;
    if (s_log_crashing) {
        _exit(128 + sig);
    }
    s_log_crashing = 1;

    int fd = (s_log_fd >= 0) ? s_log_fd : STDERR_FILENO;
    const void *addr = info ? info->si_addr : NULL;
    log_copy_crash_section(fd, sig, addr);
    if (fd != STDERR_FILENO)
        log_copy_crash_section(STDERR_FILENO, sig, addr);

#if defined(__GLIBC__) || defined(__APPLE__)
    void *frames[64];
    int n = backtrace(frames, 64);
    if (n > 0) {
        raw_write_all(fd, "Backtrace:\n");
        backtrace_symbols_fd(frames, n, fd);
        if (fd != STDERR_FILENO) {
            raw_write_all(STDERR_FILENO, "Backtrace:\n");
            backtrace_symbols_fd(frames, n, STDERR_FILENO);
        }
    }
#endif

    /* Restore default disposition, unblock the signal, and re-raise so the
     * process exits with the expected signal status / core dump. */
    struct sigaction dfl;
    memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, NULL);
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, sig);
    sigprocmask(SIG_UNBLOCK, &unblock, NULL);
    raise(sig);
    _exit(128 + sig);
}

static void install_crash_handlers(void) {
    static bool installed = false;
    if (installed) return;
    installed = true;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = log_crash_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    const int sigs[] = {
        SIGSEGV, SIGABRT, SIGFPE, SIGILL
#if defined(SIGBUS)
        , SIGBUS
#endif
    };
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
        sigaction(sigs[i], &sa, NULL);
}
#else
static LONG WINAPI log_unhandled_exception(EXCEPTION_POINTERS *info) {
    DWORD code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0;
    int fd = (s_log_fd >= 0) ? s_log_fd : 2;
    log_copy_crash_section(fd, (int)code, NULL);
    if (fd != 2) log_copy_crash_section(2, (int)code, NULL);
    return EXCEPTION_EXECUTE_HANDLER;
}

static void install_crash_handlers(void) {
    SetUnhandledExceptionFilter(log_unhandled_exception);
}
#endif

void snesrecomp_log_init(const char *path) {
    if (s_log_initialized) {
        if (!path || !*path || !strcmp(path, s_log_path)) return;
        log_lock();
        if (s_log_file) fclose(s_log_file);
        s_log_file = NULL;
        s_log_fd = -1;
        snprintf(s_log_path, sizeof(s_log_path), "%s", path);
        log_open_file();
        log_unlock();
        return;
    }

    const char *env_path = getenv("SHADOWRUN_LOG_FILE");
    if (!env_path || !*env_path) env_path = getenv("SMK_LOG_FILE");
    if (path && *path)
        snprintf(s_log_path, sizeof(s_log_path), "%s", path);
    else if (env_path && *env_path)
        snprintf(s_log_path, sizeof(s_log_path), "%s", env_path);
    else
        snprintf(s_log_path, sizeof(s_log_path), "shadowrun.log");

    const char *env_level = getenv("SHADOWRUN_LOG_LEVEL");
    if (!env_level || !*env_level) env_level = getenv("SMK_LOG_LEVEL");
    s_log_level = log_parse_level(env_level);
    s_log_console_all = getenv("SHADOWRUN_LOG_CONSOLE") != NULL ||
                        getenv("SMK_LOG_CONSOLE") != NULL;

    install_crash_handlers();
    s_log_initialized = true;
    log_open_file();

    snesrecomp_log_write(SNESRECOMP_LOG_INFO, "log.c", __LINE__,
                         "=== session start (log=%s level=%s) ===",
                         s_log_path, log_level_name(s_log_level));
}

void snesrecomp_log_shutdown(void) {
    log_lock();
    if (s_log_file) {
        fflush(s_log_file);
        fclose(s_log_file);
        s_log_file = NULL;
    }
    s_log_fd = -1;
    s_log_initialized = false;
    log_unlock();
}

void snesrecomp_log_flush(void) {
    log_lock();
    if (s_log_file) fflush(s_log_file);
    log_unlock();
}

void snesrecomp_log_set_level(SnesRecompLogLevel level) {
    if (level < SNESRECOMP_LOG_TRACE) level = SNESRECOMP_LOG_TRACE;
    if (level > SNESRECOMP_LOG_FATAL) level = SNESRECOMP_LOG_FATAL;
    s_log_level = level;
}

static void log_current_time(struct timespec *ts) {
#if defined(_WIN32)
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER ui;
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    const uint64_t epoch = 116444736000000000ULL;
    uint64_t t = ui.QuadPart > epoch ? ui.QuadPart - epoch : 0;
    ts->tv_sec = (time_t)(t / 10000000ULL);
    ts->tv_nsec = (long)((t % 10000000ULL) * 100ULL);
#else
    timespec_get(ts, TIME_UTC);
#endif
}

SnesRecompLogLevel snesrecomp_log_get_level(void) {
    return s_log_level;
}

void snesrecomp_log_vwrite(SnesRecompLogLevel level, const char *file,
                           int line, const char *fmt, va_list args) {
    if (!s_log_initialized) {
        /* Auto-init so even early errors are persisted. */
        snesrecomp_log_init(NULL);
    }
    if (level < s_log_level) return;

    char msg[2048];
    vsnprintf(msg, sizeof(msg), fmt ? fmt : "", args);

    struct timespec ts;
    log_current_time(&ts);
    struct tm tmv;
#if defined(_WIN32)
    localtime_s(&tmv, &ts.tv_sec);
#else
    localtime_r(&ts.tv_sec, &tmv);
#endif
    char stamp[32];
    snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d:%02d.%03ld",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec, ts.tv_nsec / 1000000L);

    const char *base = file ? file : "?";
    const char *slash = strrchr(base, '/');
    const char *bslash = strrchr(base, '\\');
    if (slash && slash + 1 > base) base = slash + 1;
    if (bslash && bslash + 1 > base) base = bslash + 1;

    char out[2304];
    snprintf(out, sizeof(out), "[%s] [%-5s] %s:%d: %s\n",
             stamp, log_level_name(level), base, line, msg);

    bool console = s_log_console_all || level >= SNESRECOMP_LOG_WARN;
    log_lock();
    if (s_log_file) {
        fputs(out, s_log_file);
        fflush(s_log_file);
    }
    if (console) {
        fputs(out, stderr);
        if (level >= SNESRECOMP_LOG_WARN) fflush(stderr);
    }
    log_unlock();
}

void snesrecomp_log_write(SnesRecompLogLevel level, const char *file,
                          int line, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    snesrecomp_log_vwrite(level, file, line, fmt, args);
    va_end(args);
}

void snesrecomp_log_fatal(const char *file, int line, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    snesrecomp_log_vwrite(SNESRECOMP_LOG_FATAL, file, line, fmt, args);
    va_end(args);
    snesrecomp_log_flush();
    abort();
}
