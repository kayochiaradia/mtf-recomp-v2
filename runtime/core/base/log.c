// The run's log. doc: docs/dev/reference/kernel.md#log
// One lock around a stdio stream: lines from different threads never interleave. Flushed after every line, so a
// fatal error or a watchdog exit loses nothing (the boot writes a few thousand lines; the cost does not matter).
#include "log.h"

#include <stdio.h>
#include <string.h>

#include "platform/platform.h"

static PlatMutex g_lock = PLAT_MUTEX_INIT;   // leaf lock: nothing is taken under it
static FILE *g_file;
static char g_path[1024];
static uint64_t g_t0;

int log_open(const char *dir, const char *name) {
    if (!plat_mkdir_p(dir)) return 0;
    snprintf(g_path, sizeof g_path, "%s/%s.log", dir, name);
    FILE *f = fopen(g_path, "wb");
    if (!f) {
        g_path[0] = 0;
        return 0;
    }
    plat_mutex_lock(&g_lock);
    g_file = f;
    plat_mutex_unlock(&g_lock);
    return 1;
}

const char *log_path(void) { return g_path; }

static void put(int to_stderr, const char *fmt, va_list ap) {
    char msg[2048];
    vsnprintf(msg, sizeof msg, fmt, ap);
    uint64_t now = plat_now_ns();
    plat_mutex_lock(&g_lock);
    if (!g_t0) g_t0 = now;
    uint64_t t = now - g_t0;
    char head[48];
    snprintf(head, sizeof head, "[%3llu.%06llu] T%-5u ", (unsigned long long)(t / 1000000000ull),
             (unsigned long long)(t % 1000000000ull / 1000), plat_thread_id());
    if (g_file) {
        fputs(head, g_file);
        fputs(msg, g_file);
        fputc('\n', g_file);
        fflush(g_file);
    }
    if (to_stderr || !g_file) {
        fputs(msg, stderr);
        fputc('\n', stderr);
        fflush(stderr);
    }
    plat_mutex_unlock(&g_lock);
}

void rt_logv(const char *fmt, va_list ap) { put(0, fmt, ap); }

void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    put(0, fmt, ap);
    va_end(ap);
}

void rt_say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    put(1, fmt, ap);
    va_end(ap);
}

void log_flush(void) {
    plat_mutex_lock(&g_lock);
    if (g_file) fflush(g_file);
    plat_mutex_unlock(&g_lock);
}
