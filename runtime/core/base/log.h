// The run's log: one file per run under the log folder, lines "[seconds] T<host thread> <subsystem>: message".
// doc: docs/dev/reference/kernel.md#log
#pragma once
#include <stdarg.h>

// Opens <dir>/<name>.log (creating dir). Before this, lines go to stderr only. 1 on success.
int log_open(const char *dir, const char *name);
const char *log_path(void);     // "" before log_open
void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void rt_logv(const char *fmt, va_list ap);
// A line that also goes to stderr: warnings, errors, the boot's milestones.
void rt_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_flush(void);
