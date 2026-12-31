// The operating system seen by the runtime: threads, locks, time, the guest address space's host memory, files,
// faults and the process. Everything Windows- or Linux-specific is behind this header (win32/, linux/); nothing above
// it includes an OS header. doc: docs/dev/reference/kernel.md#platform
//
// Shape adapted from mkw-recomp runtime/platform/platform.h @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT,
// Copyright (c) 2026 Adrià): the same split (one header, one implementation per OS) and the same contracts for the
// pieces kept (fixed-address reservations committed later, decommitted pages read zero, monotonic ns clock, condition
// waits with a timeout). Reduced to what phase 3 uses; written anew for the parts it keeps.
#pragma once
#include <stddef.h>
#include <stdint.h>

// ---- threads
typedef struct PlatThread PlatThread;
typedef void (*PlatThreadFn)(void *arg);
// A host thread with `stack` bytes of stack (0: the OS default) running fn(arg). NULL on failure.
PlatThread *plat_thread_start(PlatThreadFn fn, void *arg, size_t stack, const char *name);
void plat_thread_join(PlatThread *t);       // waits for fn to return, then frees t
void plat_thread_detach(PlatThread *t);     // frees t; the thread runs on
uint32_t plat_thread_id(void);              // the calling thread's OS id
void plat_yield(void);                      // gives the rest of the time slice to another ready thread
// The calling thread runs below normal priority from now on: background work (a cache saved, pipelines made ahead)
// that must not take a core from the game's threads when they want it.
void plat_thread_background(void);
// The calling thread below normal priority for the processor and last in line for the disk, to its end.
void plat_thread_background_io(void);
// The system's power saving leaves this process alone from now on: Windows runs one whose window is behind others at a
// low clock and on its slow cores, and widens its timers when the window is hidden. 0: refused (an old Windows).
int plat_power_full(void);
// When this process runs above normal priority: never, while its window has the keyboard focus, or always. Other
// programs that keep every core busy then give way to the game the player is in. It never lowers or replaces a priority
// the player gave the process. 0: the system keeps normal (Linux gives an ordinary user none above it).
// doc: docs/dev/reference/threads.md#the-process-priority
typedef enum { PLAT_PRIORITY_NORMAL, PLAT_PRIORITY_FOCUS, PLAT_PRIORITY_ALWAYS } PlatPriority;
int plat_priority_policy(PlatPriority when);
int plat_priority_raised(void);             // the process runs above normal now
int plat_has_multiple_cores(void);          // two physical cores available to this process, including affinity
uint32_t plat_cpu_count(void);              // logical processors of the host
// The host processor's name as the system gives it (Windows: the registry's ProcessorNameString, what Task Manager
// shows; Linux: /proc/cpuinfo's "model name"); 0 and "" when it gives none. doc: docs/dev/reference/perf-monitor.md#the-sources
int plat_cpu_name(char *out, size_t n);

// ---- locks. Zero-initialised objects are ready (PLAT_MUTEX_INIT / PLAT_COND_INIT).
#define PLAT_SYNC_BYTES 48
typedef struct { _Alignas(8) unsigned char o[PLAT_SYNC_BYTES]; } PlatMutex;
typedef struct { _Alignas(8) unsigned char o[PLAT_SYNC_BYTES]; } PlatCond;
#define PLAT_MUTEX_INIT {{0}}
#define PLAT_COND_INIT {{0}}
void plat_mutex_lock(PlatMutex *m);
void plat_mutex_unlock(PlatMutex *m);
int plat_mutex_trylock(PlatMutex *m);      // 1 when taken (no wait)
void plat_cond_wait(PlatCond *c, PlatMutex *m);
int plat_cond_wait_ns(PlatCond *c, PlatMutex *m, uint64_t ns);   // 0 on timeout (a spurious wakeup returns 1)
void plat_cond_signal(PlatCond *c);
void plat_cond_broadcast(PlatCond *c);
// A lock held shared by many or exclusive by one (an SRW lock; pthread_rwlock_t). Zero-initialised is ready. A
// waiting exclusive request may hold back new shared ones: a thread that must not stall the shared holders tries it.
#define PLAT_RWLOCK_BYTES 64
typedef struct { _Alignas(8) unsigned char o[PLAT_RWLOCK_BYTES]; } PlatRwLock;
void plat_rw_lock_shared(PlatRwLock *l);
void plat_rw_unlock_shared(PlatRwLock *l);
void plat_rw_lock(PlatRwLock *l);           // exclusive
int plat_rw_trylock(PlatRwLock *l);         // exclusive; 1 when taken (no wait)
void plat_rw_unlock(PlatRwLock *l);         // exclusive

// ---- time
uint64_t plat_now_ns(void);                 // monotonic, high resolution, arbitrary epoch
uint64_t plat_unix_time_ns(void);           // wall clock, ns since 1970
// The computer's local time at `unix_s` (seconds since 1970, UTC), in the time zone the user set: the calendar
// fields and the zone's offset, daylight saving and abbreviation at that time. 0 when the system cannot convert it.
typedef struct {
    int year, month, day, hour, minute, second;   // month 1..12, day 1..31
    int weekday, yearday;                          // 0 = Sunday; 0 = 1 January
    int dst;                                       // 1 while daylight saving time is in force
    int32_t utc_offset;                            // seconds east of UTC
    char zone[8];   // abbreviation ("CET"); "-03" style where the system has none (Windows: always)
} PlatLocalTime;
int plat_zone_name(char out[36]);   // IANA location name if known
int plat_local_time(int64_t unix_s, PlatLocalTime *out);
void plat_sleep_ns(uint64_t ns);            // returns no earlier than ns later
// Sleeps to plat_now_ns() == deadline on the calling thread's own high-resolution timer, with no spin: never early,
// late by what the system's timer is (Windows: about 0.4 ms whatever the system's timer resolution; Linux: tens of
// microseconds). Nothing ends it sooner. 0: the system has no such timer, the time may not have passed.
int plat_sleep_timer(uint64_t deadline);
// Returns at plat_now_ns() == deadline, or as soon after as the system allows: the frame-pacing waits (the present
// thread's display slot, the window's buffer slot). Precise (the default): one high-resolution timer per thread, made
// at its first wait and kept, up to a short margin before the deadline, then a spin to it; not precise
// (plat_sleep_precise(0), --precise-wait 0): plat_sleep_ns for the time left.
// doc: docs/dev/reference/kernel.md#sleeping-until-a-deadline
void plat_sleep_until(uint64_t deadline);
void plat_sleep_precise(int on);            // the precise-wait setting, set once at the start
int plat_sleep_is_precise(void);
uint64_t plat_thread_cpu_ns(void);          // CPU time (user + kernel) the calling thread used so far
// The same by the processor's cycle counter where the system's own count moves in whole clock ticks (Windows:
// QueryThreadCycleTime, 15.6 ms ticks otherwise; Linux: the thread clock, already precise). For short intervals.
uint64_t plat_thread_run_ns(void);
uint64_t plat_process_cpu_ns(void);         // the same for the whole process
// The whole PC's CPU time since it started, every processor summed: not idle, and in all. 0 when the system does not say.
int plat_machine_cpu_ns(uint64_t *busy, uint64_t *total);
// The process's memory: bytes in use now (private commit on Windows, resident on Linux) and its peak.
void plat_process_memory(uint64_t *now, uint64_t *peak);

// ---- accounting: what the system says about this process, for the run's memory and CPU reports.
// doc: docs/dev/reference/memory-budget.md#what-the-system-reports
typedef struct {
    uint64_t commit, commit_peak;      // private commit (Windows: the commit charge; Linux: VmData + VmStk)
    uint64_t private_ws;               // private bytes in RAM now (Windows: private working set; Linux: RssAnon)
    uint64_t ws, ws_peak;              // every byte in RAM now, shared pages included (working set; VmRSS, VmHWM)
    uint64_t ram_total, ram_free;      // the computer's RAM and what is available now
    uint64_t commit_limit, commit_used;   // the system's commit limit and charge (0 where the system has none)
} PlatProcMem;
void plat_process_memory_ex(PlatProcMem *m);   // a figure the system does not give is 0
// The committed regions of the process, lowest address first: each run of pages of one kind inside one allocation,
// with the bytes of it in RAM now (resident; 0 when want_resident is 0, which is much faster). fn returns 0 to stop.
enum { PLAT_MEM_PRIVATE, PLAT_MEM_IMAGE, PLAT_MEM_MAPPED };
typedef struct { uint64_t base, size, resident, alloc_base; int kind; } PlatMemRegion;
typedef int (*PlatMemWalkFn)(void *ctx, const PlatMemRegion *r);
void plat_mem_walk(PlatMemWalkFn fn, void *ctx, int want_resident);
// The committed and the resident bytes of [addr, addr+n). 0 when the system cannot say.
int plat_mem_usage(uint64_t addr, uint64_t n, uint64_t *committed, uint64_t *resident);
int plat_exe_image(uint64_t *base, uint64_t *size);         // the running program's own image; 0 when unknown
int plat_exe_code(uint64_t *base, uint64_t *size);          // the code inside that image; 0 when unknown
int plat_thread_stack(uint64_t *lo, uint64_t *hi);          // the calling thread's whole stack reservation
// Every thread of the process and the CPU time it used (user and kernel), threads the runtime did not start included
// (a driver's, the system's); a thread started with plat_thread_start that has ended is listed with alive 0. Returns
// how many were written (at most cap); -1 when the system cannot list them.
// run_ns: the time the thread was on a processor by the processor's cycle counter, where the system counts it
// (Windows); 0 otherwise. user_ns and kernel_ns are sampled at the system's clock tick on Windows: a thread that wakes
// in step with the clock (a periodic sleeper) is charged whole ticks it did not use, so run_ns is the one to trust.
typedef struct { uint32_t id; int alive; uint64_t user_ns, kernel_ns, run_ns; char name[48]; } PlatThreadInfo;
int plat_threads_list(PlatThreadInfo *out, int cap);

// ---- sampling: what every other thread of the process is running, for the profiler.
// doc: docs/dev/reference/profiler.md#how-a-thread-is-sampled
// A round visits each thread of the process but the caller: a thread that used CPU since its previous sample is
// stopped for an instant and its call chain read (the address it runs at, then its callers' return addresses,
// innermost first); one that used none is not stopped, and its previous chain stands. The sampler never takes a lock
// or allocates while a thread is stopped: fn runs after the thread runs again. New threads are found within ~50 ms.
enum { PLAT_SAMPLE_DEPTH = 64 };
enum {
    PLAT_SAMPLE_IDLE = 1,   // no CPU used since the previous sample: not stopped, the previous chain repeated
    PLAT_SAMPLE_CUT = 2,    // the unwind stopped before the thread's first frame (stack past the copy, no unwind data)
};
typedef struct {
    uint32_t id;       // the thread's OS id
    uint32_t flags;    // PLAT_SAMPLE_*
    uint32_t depth;    // pcs used, 1 to PLAT_SAMPLE_DEPTH
    uint64_t cpu_ns;   // the thread's CPU time so far (Windows: its cycle count turned into ns), 0 where unknown
    uint64_t pcs[PLAT_SAMPLE_DEPTH];
} PlatSample;
typedef struct PlatSampler PlatSampler;
typedef void (*PlatSampleFn)(void *ctx, const PlatSample *s);
// NULL when this system cannot sample threads: why says so (and what to do).
PlatSampler *plat_sampler_open(char *why, size_t cap);
int plat_sampler_round(PlatSampler *s, PlatSampleFn fn, void *ctx);   // one round; returns the threads visited
void plat_sampler_close(PlatSampler *s);
// The executable and the libraries loaded now: fn(ctx, base, size, path) for each (path UTF-8). Returns the count.
typedef void (*PlatModuleFn)(void *ctx, uint64_t base, uint64_t size, const char *path);
int plat_modules(PlatModuleFn fn, void *ctx);

// ---- memory. Guest address = host address: the guest's regions are reservations at fixed addresses, committed
// page by page. A decommitted page reads zero when committed again.
enum { PLAT_PROT_NONE = 0, PLAT_PROT_READ = 1, PLAT_PROT_RW = 3, PLAT_PROT_RX = 5 };
uint64_t plat_page_size(void);              // 4096 on every host this runtime builds for (checked at start)
int plat_mem_reserve(uint64_t addr, uint64_t n);    // [addr, addr+n) reserved, no access; 1 on success, 0 if taken
// plat_mem_reserve's region as adjacent reservations of chunk bytes (Windows; elsewhere plat_mem_reserve), so a query
// of a committed address stops at the next boundary (memory.md#bounded-reservations). Startup only, one thread.
// chunk: a power of two, a multiple of 64 KiB. Every call below takes ranges crossing the boundaries as it takes ranges
// inside one reservation. counts: pairs of chunks split, and pairs kept as one reservation (a half refused, or the
// whole region when part of it was taken: then it is one reservation, as plat_mem_reserve makes).
typedef struct { uint64_t split, fallbacks; } PlatMemBlocks;
int plat_mem_reserve_blocks(uint64_t addr, uint64_t n, uint64_t chunk, PlatMemBlocks *counts);
void plat_mem_release(uint64_t addr, uint64_t n);   // gives a whole reservation back
int plat_mem_commit(uint64_t addr, uint64_t n);     // read-write pages inside a reservation; 1 on success
int plat_mem_short(void);   // right after a refused commit, on its thread: 1 when memory was short, 0: another reason
int plat_mem_decommit(uint64_t addr, uint64_t n);   // pages dropped and inaccessible again; 1 on success
int plat_mem_protect(uint64_t addr, uint64_t n, int prot);   // committed pages only; 1 on success
void *plat_mem_alloc(size_t n);             // host pages anywhere, read-write and zeroed (NULL on failure)
// n bytes of address space anywhere, no access and no write tracking (NULL on failure): plat_mem_commit makes pages of
// it read-write and zeroed, plat_mem_free gives it all back. For a big table that is mostly never used.
void *plat_mem_reserve_any(size_t n);
// The pages of [addr, addr+n) (inside one region reserved above) the CPU wrote since the last reset (reset: from now
// on): their addresses in pages[] (room for n / 4096). The count; -1 when this host does not track writes.
int64_t plat_mem_written(uint64_t addr, uint64_t n, uint64_t *pages, int reset);
void plat_mem_free(void *p, size_t n);
// Asks for the file-backed pages of [addr, addr+n) to be read into RAM now (Windows: returns when they are). 1 when asked.
int plat_mem_prefetch(uint64_t addr, uint64_t n);

// ---- faults. The hook runs on the faulting thread for an access violation at `addr` (any thread, guest or host
// code); it returns 1 when it made the access valid (the access is retried), 0 to report the fault as a crash.
typedef struct { uint64_t addr, pc; int write; uint32_t os_code; } PlatFault;
void plat_fault_hooks(int (*retry)(const PlatFault *f), void (*crash)(const PlatFault *f));
// Windows: called after a thread's stack waited ms for memory with `unused` bytes of it left; given 0: none came, and
// the crash hook is next. Elsewhere never called. doc: docs/dev/reference/memory.md#a-stack-that-cannot-grow
void plat_stack_hook(void (*said)(int ms, uint64_t unused, int given));
int plat_env_set(const char *name, const char *value);   // this process's environment (NULL: removed); 1 on success

// ---- watched pages: every access to some pages reported, one by one, while native code runs (the NVN driver probe,
// docs/dev/reference/nvn-objects.md#the-probe). The caller closes pages with plat_mem_protect (PLAT_PROT_NONE: reads
// and writes fault; PLAT_PROT_READ: writes fault). While a watch is open, a fault goes first to fn on the faulting
// thread: fn returns -1 for an address it does not watch (the fault goes on to the other handlers), else the
// protection the page gets back after the access. The page is opened for that one instruction (the CPU's trap flag),
// then closed again, so each access is reported with its own address and the next one faults too. One watch at a
// time; one thread at a time may run code that touches watched pages. 1 on success.
typedef int (*PlatWatchFn)(void *ctx, uint64_t addr, int write);
int plat_watch_begin(PlatWatchFn fn, void *ctx);
void plat_watch_end(void);

// ---- files (paths are UTF-8; '/' and '\\' both separate on Windows)
typedef struct PlatFile PlatFile;
PlatFile *plat_file_open(const char *path);                         // read-only; NULL when it cannot be opened
int64_t plat_file_pread(PlatFile *f, void *buf, uint64_t n, uint64_t off);   // bytes read (short at the end), -1 error
int64_t plat_file_size(PlatFile *f);
void plat_file_close(PlatFile *f);
uint8_t *plat_file_read(const char *path, uint64_t *size);   // whole file, malloc'd (+1 zero byte); NULL on error
int plat_file_write(const char *path, const void *data, uint64_t n);   // create or truncate; 1 when all bytes landed
// Replaces path with data as one step: written whole to <path>.tmp, flushed to the disk, then renamed over path, so a
// crash or power loss leaves either the old file or the new one, never a mix. 1 on success.
// doc: docs/dev/reference/saves.md#atomic-writes
int plat_file_replace(const char *path, const void *data, uint64_t n);
int plat_file_exists(const char *path);
// Read-write files and folders, for the save data store (runtime/sdk/fs/save_store.c; docs/dev/reference/saves.md).
// Each returns 1 on success, 0 on failure, unless it says otherwise.
PlatFile *plat_file_open_rw(const char *path);                      // an existing file, for reading and writing
int64_t plat_file_pwrite(PlatFile *f, const void *buf, uint64_t n, uint64_t off);   // bytes written, -1 error
int plat_file_set_size(PlatFile *f, uint64_t n);                    // grows with zeros or cuts
int plat_file_flush(PlatFile *f);                                   // to the disk
// The file at path, made when missing, held by this handle alone: no other process gets it until it is closed or this
// process ends, however it ends. NULL when it could not be had; *taken: because another holds it.
PlatFile *plat_file_lock(const char *path, int *taken);
int plat_file_create(const char *path, uint64_t size);              // a new file of size zero bytes; 0 if it exists
int plat_file_delete(const char *path);
int plat_dir_create(const char *path);                              // one new folder; 0 if it exists
int plat_dir_delete(const char *path);                              // an empty folder
int plat_rename(const char *from, const char *to);                  // a file or folder; 0 if `to` exists
int plat_path_kind(const char *path);                               // 0 nothing there, 1 a file, 2 a folder
// Calls fn for each entry of a folder but "." and ".." (name UTF-8, is_dir, size of a file); fn returns 0 to stop.
// Returns the number of entries visited, -1 when the folder cannot be read.
typedef int (*PlatDirFn)(void *ctx, const char *name, int is_dir, uint64_t size);
int plat_dir_list(const char *path, PlatDirFn fn, void *ctx);
int plat_mkdir_p(const char *path);                                 // every missing directory of path; 1 on success
int plat_exe_dir(char *out, size_t cap);                            // folder of the running executable, no separator
int plat_path_seeks(const char *path);   // 1 when path is on a hard disk (reads out of order cost seeks); 0: no, unknown
// A TrueType font the host system has for Latin text (Windows: Arial in the Fonts folder; Linux: DejaVu Sans where
// the common distributions put it). 1 with its path in out, 0 when none is there. doc: docs/dev/reference/fonts.md
int plat_system_font(char *out, size_t cap);

// ---- audio output: the default device in shared mode, 16-bit PCM (the system converts rate and layout as needed).
// doc: docs/dev/reference/audio-sink.md
typedef struct PlatAudio PlatAudio;
// Opens the default output device for interleaved frames of `channels` samples at `rate` (channel order: front left,
// front right, then for 6 channels front center, low frequency, back left, back right). NULL when there is no device
// or it refuses the format: why says why.
PlatAudio *plat_audio_open(int rate, int channels, char *why, size_t cap);
int plat_audio_device_channels(void);       // the default device's own channel count; 0 when unknown
int plat_audio_write(PlatAudio *a, const int16_t *frames, int n);   // queues up to n frames; returns how many
uint64_t plat_audio_played(PlatAudio *a);   // frames the device has taken off its buffer since the open
int plat_audio_period(PlatAudio *a);         // frames the device takes off its buffer at a time; 0 when unknown
// The buffer asked of PulseAudio, in frames at `rate`. Left to itself the server starts playing at about the whole
// target, more than the ADSP keeps queued: the stream could wait for its start forever. So the start is said, at one
// period, and the ADSP is told that period and keeps two (sink_device.c).
typedef struct { uint32_t period, prebuf, minreq, target; } PlatAudioQueue;
static inline PlatAudioQueue plat_audio_queue(int rate) {
    uint32_t ms5 = (uint32_t)rate / 200;
    // The target has room for the ADSP's two periods and the block it adds, so a write does not block (20 + 5 ms).
    return (PlatAudioQueue){.period = 2 * ms5, .prebuf = 2 * ms5, .minreq = ms5, .target = 6 * ms5};
}
// 1 when the device is gone or the system's default output is another one now (Linux: the server moves streams by
// itself; 1 when it stopped taking frames). From any thread. doc: docs/dev/reference/audio-sink.md
int plat_audio_lost(PlatAudio *a);
void plat_audio_close(PlatAudio *a);

// ---- the audio output of a DualSense on a cable, whose volume also scales its HD rumble (Windows). One thread.
// doc: docs/dev/reference/input.md#a-wired-dualsenses-volume
typedef enum {
    PLAT_HAPTICS_NONE,      // the system shows no such output (now)
    PLAT_HAPTICS_HELD,      // at 100 % and unmuted until the release; said: "from 0%"
    PLAT_HAPTICS_DEFAULT,   // it is the system's default output: the player listens to it, so it is left alone
} PlatHaptics;
PlatHaptics plat_haptics_hold(char *said, size_t cap);
int plat_haptics_held(void);        // how many outputs are held and still there; one that is gone is dropped
void plat_haptics_release(void);    // the player's volume and mute again, unless they changed it meanwhile

// ---- shared libraries (the Vulkan loader, the X11 client library): NULL when the system has none
int plat_path_absolute(const char *path);
#ifdef _WIN32
void *plat_lib_open_local(const char *path);   // absolute UTF-8 path, resolves siblings in the DLL directory
#endif
void *plat_lib_open(const char *name);      // "libX11.so.6"
void *plat_lib_open_system(const char *name);   // Windows: from System32 only, never a file beside the program
void *plat_lib_sym(void *lib, const char *name);
void plat_lib_close(void *lib);

// ---- a window for the picture (the Vulkan back end's present thread). The window never captures the mouse or grabs
// the keyboard and never changes display settings; it takes the focus when it opens only when asked
// (plat_window_focus_on_open); it goes full screen (borderless, over its monitor) only when asked. The presenter
// polls for close. Win32 dispatches on its own thread, X11 on the caller.
// ---- the monitors, from any thread. doc: docs/dev/reference/window.md#the-monitor
typedef struct { char id[64], name[64]; int width, height; } PlatMonitor;   // id: the system's; name: its maker's
typedef struct { int width, height, hz; } PlatMode;                         // width 0: the desktop's own mode
int plat_monitor_list(PlatMonitor *out, int cap);   // the monitors on, in the system's order; how many (at most cap)
int plat_monitor_modes_supported(void);             // 1 where full screen can change a monitor's mode (Windows)
int plat_monitor_modes(const char *id, PlatMode *out, int cap);   // the modes a monitor lists ("": the first), in its order
// doc: docs/dev/reference/window.md#window-thread
typedef struct PlatWindow PlatWindow;
// The monitor windows opened from now on are put on, by a PlatMonitor's id ("": where the system puts them). Also the
// one plat_window_work_area(NULL) answers for. On the thread that opens them.
void plat_window_open_on(const char *monitor);
// A window whose drawable area is w x h pixels (smaller when the screen's work area is), with title. NULL when the
// system has no display (why says so).
PlatWindow *plat_window_open(const char *title, int w, int h, char *why, size_t cap);
int plat_window_pump(PlatWindow *w);        // polls events and cursor state, 0 once the user closed it
#ifdef _WIN32
int plat_window_test_messages(PlatWindow *w);   // window-owner self-test: F8, focus loss, close
int plat_window_test_focus(PlatWindow *w, int focused);   // cpu-priority self-test: the focus comes or goes
#endif
void plat_window_size(PlatWindow *w, int *width, int *height);   // the drawable area now
int plat_window_focused(PlatWindow *w);     // 1 while it has the keyboard focus (input reads only then)
// Present thread only. Rates are millihertz, zero when the platform cannot identify them.
typedef enum { PLAT_VRR_UNKNOWN, PLAT_VRR_ON, PLAT_VRR_OFF } PlatVrr;
typedef struct {
    char name[40];
    uint32_t refresh_mhz, min_mhz, max_mhz;
    PlatVrr vrr;
} PlatDisplay;
PlatDisplay plat_window_display(PlatWindow *w);
// ---- monitors that went away or came back, and changes of the desktop's display mode, as the window's thread was told
// of them (Windows; elsewhere none is reported). From any thread.
// doc: docs/dev/reference/window.md#monitors-that-come-and-go
typedef enum { PLAT_DISPLAY_REMOVED, PLAT_DISPLAY_ARRIVED, PLAT_DISPLAY_CHANGED, PLAT_DISPLAY_KINDS } PlatDisplayKind;
typedef struct {
    uint64_t ns;           // plat_now_ns when the message was handled
    PlatDisplayKind kind;
    int width, height;     // a change's: the size the message gives
} PlatDisplayEvent;
uint32_t plat_window_display_events(void);   // how many so far: one atomic load
int plat_window_display_event(uint32_t n, PlatDisplayEvent *out);   // the n-th, from 0; 0 when no longer kept
// How many of each kind. 0 when the system does not tell of monitors that go away and come back.
int plat_window_display_counts(uint32_t count[PLAT_DISPLAY_KINDS]);
// The Vulkan surface of the window: the instance extension it needs ("VK_KHR_win32_surface"), and the surface made
// with it (instance: a VkInstance, get_proc: its vkGetInstanceProcAddr; *surface: a VkSurfaceKHR). 1 on success.
const char *plat_window_vk_extension(void);
int plat_window_vk_surface(PlatWindow *w, void *instance, void *get_proc, uint64_t *surface, char *why, size_t cap);
void plat_window_close(PlatWindow *w);
// Full screen: the window without its frame covering the monitor it is on, or back to the frame and place it had.
// mode: the display mode the monitor takes meanwhile (exclusive full screen; width 0: none, borderless). While
// another program is in front the desktop has its own mode back and the window is minimized. On the thread that opened
// it. 1 when done; 0 when the monitor refused the mode (the window is then borderless).
int plat_window_fullscreen(PlatWindow *w, int on, PlatMode mode);
// The window moved to a monitor (a PlatMonitor's id), centred at the size it has, or covering it in full screen.
// On the thread that opened it. 1 when done or already there; 0 when that monitor is not there.
int plat_window_to_monitor(PlatWindow *w, const char *monitor);
// ---- the window's size (the window-size setting). doc: docs/dev/reference/window.md#the-size
// The largest drawable area a framed window can have on the monitor w is on (NULL: the monitor a new window opens on),
// in pixels: the monitor's work area (without the taskbar) less the window's frame at that monitor's scale. 1 when
// known; 0 otherwise (*width, *height left as they were).
int plat_window_work_area(PlatWindow *w, int *width, int *height);
// Makes the drawable area width x height pixels, the window centred on its monitor's work area, made smaller keeping
// its shape where that does not fit. fixed 1: a size the player chose, kept in pixels when the window moves to a
// monitor of another scale; 0: the system's proposal is taken then (Automatic). In full screen it is the size the
// window gets back on leaving it. On the thread that opened it. 1 when done.
int plat_window_resize(PlatWindow *w, int width, int height, int fixed);
// 1, once, after the player resized the window by hand (a drag of its frame that ended with another size; not
// maximised, not full screen), with its drawable area then; 0 otherwise. On the thread that pumps it.
int plat_window_resized_by_hand(PlatWindow *w, int *width, int *height);
// 1 where the desktop lets a program size its own window (Windows; Linux on an X11 or XWayland desktop); 0 under a
// compositor that sizes every window itself (gamescope: the Steam Deck's Game Mode).
int plat_window_sizable(void);
// The icon windows opened from now on show, RGBA rows of size x size pixels (copied). Linux sets it on the window;
// Windows shows the program's own icon resource and ignores this.
void plat_window_icon(const uint8_t *rgba, int size);
// How windows opened from now on are shown: 1 in front with the keyboard focus, as a program the player started (a
// controller then works without a click; the system may refuse while the user works in another program, and flashes
// the window's taskbar button instead), 0 behind what has the focus (automated runs). Default 0.
// doc: docs/dev/reference/window.md#the-focus
void plat_window_focus_on_open(int focus);
// The window as the desktop rules see it (runtime/app/desktop.c), from any thread: one is open; it has the keyboard
// focus; it is minimized (Windows; 0 elsewhere); when the pointer last moved over it (plat_now_ns; 0: never); the
// pointer is hidden over it now.
typedef struct { int open, focused, minimized; uint64_t moved_ns; int cursor_hidden; } PlatWindowState;
void plat_window_state(PlatWindowState *out);
// The pointer over the window's drawable area hidden until it next moves (1), or shown again (0). Any thread; the
// window's thread applies it at its next pump, and shows it again itself at the first movement.
// doc: docs/dev/reference/window.md#the-pointer
void plat_cursor_hide(int hide);
// The display (and the computer) kept awake (1), or left to the system's idle timers again (0). Called from one thread
// only, which stays for the run (Windows ties the request to the calling thread). 1 when done; 0 when this system has
// no way to do it here (plat_display_awake_supported says so beforehand). doc: docs/dev/reference/window.md#keep-awake
int plat_display_awake(int on);
int plat_display_awake_supported(void);
// What the executable's manifest made of this process (Windows): *dpi_v2 1 when the system runs it per-monitor DPI
// aware (v2), *utf8 1 when its code page is UTF-8. Returns 1 on Windows, 0 where executables carry no manifest (Linux).
// doc: docs/dev/reference/window.md#the-manifest
int plat_manifest_in_effect(int *dpi_v2, int *utf8);

// ---- the mouse over the picture's window, from its own messages (no capture, no clipping, nothing taken from other
// programs): the pointer in the window's pixels, the buttons held, the wheel's notches since the last read. Any
// thread. doc: docs/dev/reference/ui.md#input
typedef struct {
    int x, y, inside;    // inside: the pointer is over the window's drawable area
    unsigned buttons;    // bit 0 left, bit 1 right
    int wheel;           // notches since the last plat_mouse (up positive)
} PlatMouse;
void plat_mouse(PlatMouse *out);   // the wheel's count is taken (reset to 0)
// The window's messages report the mouse (and the self-tests); wheel is added to the count.
void plat_mouse_set(int x, int y, int inside, unsigned buttons, int wheel);

// ---- the keyboard, as the picture's window receives it: its own key messages (no hook, no raw input, nothing taken
// from other programs). A key is down from its press in the window to its release; losing the focus lets every key go.
// Read from any thread. doc: docs/dev/reference/input.md#the-keyboard
typedef enum {
    PLAT_KEY_NONE,
    PLAT_KEY_A, PLAT_KEY_B, PLAT_KEY_C, PLAT_KEY_D, PLAT_KEY_E, PLAT_KEY_F, PLAT_KEY_G, PLAT_KEY_H, PLAT_KEY_I,
    PLAT_KEY_J, PLAT_KEY_K, PLAT_KEY_L, PLAT_KEY_M, PLAT_KEY_N, PLAT_KEY_O, PLAT_KEY_P, PLAT_KEY_Q, PLAT_KEY_R,
    PLAT_KEY_S, PLAT_KEY_T, PLAT_KEY_U, PLAT_KEY_V, PLAT_KEY_W, PLAT_KEY_X, PLAT_KEY_Y, PLAT_KEY_Z,
    PLAT_KEY_0, PLAT_KEY_1, PLAT_KEY_2, PLAT_KEY_3, PLAT_KEY_4, PLAT_KEY_5, PLAT_KEY_6, PLAT_KEY_7, PLAT_KEY_8,
    PLAT_KEY_9,
    PLAT_KEY_SPACE, PLAT_KEY_ENTER, PLAT_KEY_ESCAPE, PLAT_KEY_TAB, PLAT_KEY_BACKSPACE,
    PLAT_KEY_LSHIFT, PLAT_KEY_RSHIFT, PLAT_KEY_LCTRL, PLAT_KEY_RCTRL, PLAT_KEY_LALT, PLAT_KEY_RALT,
    PLAT_KEY_UP, PLAT_KEY_DOWN, PLAT_KEY_LEFT, PLAT_KEY_RIGHT,
    PLAT_KEY_F1, PLAT_KEY_F2, PLAT_KEY_F3, PLAT_KEY_F4, PLAT_KEY_F5, PLAT_KEY_F6, PLAT_KEY_F7, PLAT_KEY_F8,
    PLAT_KEY_F9, PLAT_KEY_F10, PLAT_KEY_F11, PLAT_KEY_F12,
    PLAT_KEY_COUNT
} PlatKey;
int plat_key_down(PlatKey k);   // 1 while k is held in the focused window
void plat_keys_sample(uint8_t down[PLAT_KEY_COUNT]);   // HID only: held keys and presses since its last sample
void plat_key_set(PlatKey k, int down);   // the window's own key messages (and the self-tests) report a key
// fn(ctx, k) at each press of a key (not at its repeats), on the thread reporting it. The observer must
// not block or replace itself. One observer (the settings menu's F1, F10 and F11); NULL: none.
void plat_key_observe(void (*fn)(void *ctx, PlatKey k), void *ctx);
void plat_keys_release(void);   // every key let go (the window lost the focus)
// 1 while the picture's window has the keyboard focus, and in a run with no window (null graphics, the self-tests):
// gamepads, which the system lets every program read, count for the game only then. Read from any thread.
int plat_input_focused(void);
// Zero in the background. Changes even if focus left and returned between two polls.
uint64_t plat_input_session(void);

// ---- process
// Runs a program (argv[0], searched on PATH) in cwd (NULL: this one) and waits for it; its output (stdout and stderr)
// is kept in out, the last cap - 1 bytes. Returns its exit code, -1 when it could not start.
int plat_process_run(const char *const *argv, const char *cwd, char *out, size_t cap);
uint32_t plat_process_id(void);
// Starts argv[0] (a path) with argv as a process of its own, not waited for and not tied to this one (the settings
// menu's "restart now"). 1 when it started.
int plat_process_start(const char *const *argv);
int plat_exe_path(char *out, size_t cap);   // the running executable's path
int plat_random(void *out, size_t n);       // cryptographically random bytes; 1 on success
// The user's language as a BCP 47 tag ("pt-BR", "en-US"); 0 when the system names none.
int plat_user_language(char *out, size_t cap);
void plat_exit(int code) __attribute__((noreturn));   // ends every thread now (no atexit handlers)
