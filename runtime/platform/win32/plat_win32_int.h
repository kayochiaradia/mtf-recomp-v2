// What the Windows platform files share among themselves only.
#pragma once
// A thread plat_thread_start made is about to end: its CPU time and name are kept for plat_threads_list.
void plat_win32_thread_ended(const char *name);
void plat_win32_file_thread_ended(void);          // closes the ending thread's read event
void plat_win32_stack_thread(size_t reserved);    // first in each thread: keeps stack for the overflow exception itself
int plat_win32_stack_grow(void);                  // at a stack overflow: 1 when memory came and the thread can go on
// ns per unit of QueryThreadCycleTime (the processor's time stamp counter), measured from the program's start.
double plat_win32_ns_per_cycle(void);
