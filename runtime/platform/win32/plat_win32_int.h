// What the Windows platform files share among themselves only.
#pragma once
// A thread plat_thread_start made is about to end: its CPU time and name are kept for plat_threads_list.
void plat_win32_thread_ended(const char *name);
// ns per unit of QueryThreadCycleTime (the processor's time stamp counter), measured from the program's start.
double plat_win32_ns_per_cycle(void);
