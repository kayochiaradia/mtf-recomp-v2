// The CPU account: the CPU time of every host thread at the end of a run, by name, and how often each waiting place
// woke a thread with nothing to do. doc: docs/dev/reference/memory-budget.md#cpu-time
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "platform/platform.h"

// A place where a thread waits for work (a queue's condition, a timed sleep in a polling loop), by name, made on
// first use. 0: none.
typedef int CaSite;
CaSite ca_site(const char *name);
void ca_wake(CaSite s, int had_work);   // the wait at s ended: with work to do, or for nothing (a timeout, a poll)
// Names a host thread the kernel knows (a guest thread: the game's own name, its priority, its waits). fn writes the
// label for the thread with that OS id and returns 1, or returns 0 for a thread that is not its own.
void ca_namer(int (*fn)(uint32_t os_id, char *out, size_t n));
// For a sampler of thread shares (the performance monitor): a thread's CPU time by the account's rule (the processor's
// cycle counter where the system counts it, else user + kernel), and its label from the namer (0: none, or not a
// thread the namer knows). doc: docs/dev/reference/perf-monitor.md#the-sources
uint64_t ca_thread_cpu(const PlatThreadInfo *t);
int ca_label(uint32_t os_id, char *out, size_t n);
void ca_report(void);   // to the log and <log>-cpu.tsv
void ca_reset(void);
// For the self-tests: wakes and idle wakes counted at a site.
void ca_counts(CaSite s, uint64_t *wakes, uint64_t *idle);
