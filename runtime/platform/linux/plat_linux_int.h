// What the Linux platform files share among themselves only.
#pragma once
// A thread plat_thread_start made is about to end: its CPU time and name are kept for plat_threads_list.
void plat_linux_thread_ended(const char *name);
