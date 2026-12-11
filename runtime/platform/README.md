# runtime/platform

(Phase 3) The operating system, behind one header. Nothing above this folder includes an OS header.
Reference: `docs/dev/reference/kernel.md#platform`, `memory.md#host-memory`.

Mutex arbitration asks `plat_has_multiple_cores` whether the caller can use two physical cores. The Windows
implementation intersects core masks with process affinity. Linux checks sibling lists for the CPUs allowed by
scheduler affinity. See [Mutex spin](../../docs/dev/reference/threads.md#mutex-spin).

| File | What it does |
|---|---|
| `platform.h` | Threads (and a background priority for a thread's own work), locks (exclusive, and shared/exclusive) and condition variables, the monotonic clock and sleeps, fixed-address reservations and commits (and an untracked reservation anywhere, for the dispatch table), the fault hook, UTF-8 files (positioned reads and writes from any thread, resize, flush, atomic replace), folders (create, delete, rename without replacing, kind, list), the user's language, random bytes, the process. |
| `plat_ngx.h`, `win32/plat_win32_ngx.c`, `linux/plat_linux_ngx.c` | Locates the optional installed NGX driver core and converts the feature directory to the platform wide-character ABI. |
| `plat_jmp.h` | `__builtin_setjmp`/`__builtin_longjmp` for leaving guest code without unwinding (`threads.md#leaving-guest-code`). |
| `win32/plat_win32.c`, `plat_win32_mem.c`, `plat_win32_file.c`, `plat_win32_dir.c` | Windows: SRW locks (exclusive and shared), `THREAD_PRIORITY_BELOW_NORMAL` for background threads, QPC, a high-resolution waitable timer, a vectored exception handler; `VirtualAlloc` reservations; wide-character paths, overlapped file handles (reads from several threads do not serialize); folders. |
| `linux/plat_linux.c`, `plat_linux_mem.c`, `plat_linux_file.c`, `plat_linux_dir.c` | Linux: pthreads (mutexes, read-write locks; a nice value of 10 for background threads), `CLOCK_MONOTONIC`, a SIGSEGV handler on an alternate stack; `mmap` with `MAP_FIXED_NOREPLACE`; POSIX files. Compiled and self-tested in WSL Ubuntu 24.04 (clang 18). |
| `win32/plat_win32_acct.c`, `linux/plat_linux_acct.c`, `win32/plat_win32_int.h`, `linux/plat_linux_int.h` | the accounts' view of the system (`docs/dev/reference/memory-budget.md#what-the-system-reports`): the process's commit and working sets, the walk of committed regions, pages in RAM for a range, the program image, a thread's stack range, every thread's CPU time (ended threads kept in a table; the `_int.h` headers declare the hook the thread start calls) |
| `win32/plat_win32_sample.c`, `linux/plat_linux_sample.c` | the profiler's thread sampler (`docs/dev/reference/profiler.md#how-a-thread-is-sampled`): each other thread's call chain in turn (Windows: stop it, copy its stack, unwind the copy with the image's unwind tables after it runs again; Linux: a real-time signal whose handler runs `backtrace`), a waiting thread left alone; the process's loaded modules |
| `win32/plat_win32_window.c`, `linux/plat_linux_window.c` | The picture's window (phase 5c) and, from phase 9, the keyboard as that window receives it (its own key messages, every key let go when it loses the focus) and whether it has the focus (`plat_input_focused`: the gamepads count for the game only then; `docs/dev/reference/input.md#the-keyboard`); (plano-10) the desktop's side of it: opening in front with the focus or not, the pointer hidden over it, its state for the desktop's rules, the display kept awake (Windows), what the manifest made of the process (`docs/dev/reference/window.md`). |
