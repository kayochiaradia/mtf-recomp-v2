# Threads, cores and synchronization

## What it is

Guest threads (the game's and the SDK's `nn::os::Thread`s), the six virtual cores they run on, and the SVCs that make
threads wait for each other: WaitSynchronization, the user-mode mutex and condition variable SVCs, and the address
arbiter. `runtime/core/kernel/kern_thread.c` and `kern_sync.c`.

## How it works

### Creating and starting

`svcCreateThread(entry, arg, stack_top, priority, core)` checks as Horizon does: the priority inside the NPDM's range
(28..59 for this game; InvalidPriority), the core inside the process's mask or -2 for the NPDM's default core
(InvalidCoreId), at most 96 threads alive (the application's thread resource limit; OutOfResource). It allocates the
thread's thread local region (0x200 bytes in the kernel region: the IPC message buffer and the SDK's fields;
`TPIDRRO_EL0` points at it) and a handle. `svcStartThread` creates the host thread: one host thread per guest thread,
with 256 MiB of reserved host stack (lifted code nests one C frame per guest call), which waits for a virtual core and
then enters the guest entry with `x0 = arg` and `sp = stack_top`. Thread ids start at `0x51`. A
guest thread that returns from its entry function ends the process (exit 71): on the console it would run into the
SDK's own exit path, which never returns.

`svcStartThread` returns once the new thread has reached the scheduler: it holds a virtual core or waits in the queue
for one. Horizon's StartThread puts the thread on its scheduler before it returns, so a thread with a free core runs
at once and one without is queued before its creator's next instruction; here the system starts the host thread some
time later (a fraction of a millisecond, more on a busy PC), and a creator that went on at once could reuse what it
passed the thread before the thread existed (the boot does: [below](#what-we-do-the-same-and-where-we-differ)). The
creator waits with the kernel lock released (on a condition variable, no spinning) and keeps its own core, as a
thread in an SVC does; the new host thread sets the flag under the lock just before it takes or queues for its core.
The wait is bounded by `thread-start-wait` (1000 ms): past it StartThread returns, the log says `kernel: thread ...
did not reach the scheduler within N ms`, and the thread runs when its host thread gets there. `thread-start-wait 0`
returns at once, the earlier behaviour. The callers of `thread_start_locked` (`svcStartThread`, the main thread's
start, the system process's threads) hold nothing the lock's release would invalidate; the flag the creator waits on is
on its own stack, because a thread that started may also have run and ended before the creator looks again.

The thread object is signalled when the thread exits (WaitSynchronization on a thread handle waits for its end). The
host thread's resources are freed when the last reference goes; the start block a new host thread reads is owned by
that thread (it frees it), so a thread that exits at once never leaves its creator reading freed memory.

### Virtual cores

Six virtual cores, as the console gives an application (core mask `0x3f` from the NPDM). A thread holds a core while
it runs guest code and gives it up where Horizon would switch threads: in a wait (WaitSynchronization, ArbitrateLock,
WaitProcessWideKeyAtomic, WaitForAddress, SleepThread), at exit, and around a request to a system service when
`ipc-yield` is on (the default), as a client thread blocked in IPC does on the console. A free core goes to the best
waiter whose mask allows it: the lowest priority number, then the earliest arrival. When a better thread waits and
every core it may use is held by a worse one, the worst holder is asked to give its core up at its next checkpoint (an
SVC or an indirect call, where the generated C checks `cpu->preempt`). There are no preemption timers: two threads of
the same priority do not take turns on one core unless one of them waits.

### Core masks

`svcSetThreadCoreMask(handle, ideal, mask)` checks as mesosphere's `SetThreadCoreMask` / `KThread::SetCoreMask` do:
ideal -2 means the NPDM's default core and a mask of that core alone; otherwise a zero mask is InvalidCombination, a
mask outside the process's cores is InvalidCoreId, an ideal core of 6 or more is InvalidCoreId and one outside the
mask InvalidCombination; ideal -1 (none) is accepted; ideal -3 keeps the current ideal core unless the new mask
leaves it out (then the highest core of the mask). A thread whose new mask leaves out the core it holds moves to a
core of the mask at its next checkpoint (the self-test `threads` checks it).
`svcGetCurrentProcessorNumber` answers the core the thread holds.

### Synchronization

The rules below are Horizon's as Atmosphère's mesosphere implements them (`kern_k_synchronization.cpp`,
`kern_k_condition_variable.cpp`, `kern_k_address_arbiter.cpp`), read for behaviour; the code is ours, after
mkw-recomp's `kernel_svc.c`. Every wait list wakes by priority, then arrival.

### Waiting on handles

`svcWaitSynchronization(handles, count, timeout)`: 0 to 64 handles (OutOfRange otherwise). In mesosphere's order: if
one object is signalled, its index is returned; else a zero timeout returns TimedOut; else a pending cancel (set by
`svcCancelSynchronization` on this thread while it was not waiting) returns Cancelled and is consumed; else the thread
waits (giving up its core) until an object is signalled, the timeout passes or it is cancelled. Waitable objects:
threads (signalled at exit), readable events, and sessions' events from services.

### Mutexes and condition variables

The SDK's mutex is a 32-bit tag word in guest memory: 0 when free, the owner's handle when held, with bit 30
(`0x40000000`, the waiters bit) set while others wait. Uncontended locks never reach the kernel.

- `svcArbitrateLock(owner, addr, tag)`: if the word is still `owner | waiters`, the caller waits on the owner;
  else it returns at once (the lock changed hands; the SDK retries).
- `svcArbitrateUnlock(addr)`: hands the mutex to the best waiter on it: the word becomes that waiter's tag, with the
  waiters bit if more wait; 0 when none.
- `svcWaitProcessWideKeyAtomic(addr, key, tag, timeout)`: writes 1 to the key's word ("has waiters") before
  releasing the mutex, as mesosphere does, then releases it and waits on the key.
- `svcSignalProcessWideKey(key, count)`: each signalled waiter (count <= 0: all) takes the mutex if it is free, or
  goes on to wait on the owner (keeping its timeout). When no waiter is left on the key, the key's word becomes 0;
  a waiter that timed out leaves the word at 1 until the next signal clears it.
- A thread that exits holding a mutex leaves its waiters blocked until its thread object is destroyed (its last
  handle closed); then each ends its wait with InvalidState, as mesosphere's `KThread::Finalize` cancels them
  (`sync_owner_gone_locked`).

### Mutex spin

Horizon takes a mutex waiter off its core and transfers ownership to the best waiter on unlock. The PC keeps that
queue, priority and arrival order, the tag and waiters bit, and the transfer of the remaining waiters to the new
owner. The kernel uses the waiters' current priorities. It has no priority donation. A cancellation during
ArbitrateLock stays pending for the next blocking WaitSynchronization. ExitThread runs on the exiting thread itself.

`--mutex-spin N` (Advanced → System, **Mutex spin time**) sets a 0–200 µs budget at startup. Zero takes the original
condition wait immediately. With a positive budget, the waiting host thread gives up its virtual core before
polling. A seventh runnable thread can use that core even if the mutex owner needs the seventh thread to make
progress. Every grantee takes a virtual core through the usual scheduler before returning to guest code.

Under the kernel lock, a nonnegative `cur_core` identifies an owner to which the virtual scheduler has assigned a
core. The host OS can still deschedule that thread. A waiter polls only when the owner has a core and startup found
at least two physical cores available to the process. Missing topology information falls back to sleep. An owner
giving up its core or handing another waiter the mutex ends polling for its affected waiters. Each poll checks the
wake flag and executes the x86 PAUSE instruction. Every 16 pauses it checks the monotonic clock. Host preemption
can extend the elapsed time beyond the budget. The waiter always checks for a grant under the kernel lock before
entering the condition wait. [Kernel lock order](../../../runtime/core/kernel/README.md#lock-order)

**The spin option is not measured in the game yet.** The baseline was measured on 2026-12-11, Windows 11,
i9-11900K (8 cores, 16 threads), Free Play court route, `--wait-stats 1`. At the players' entrance, about seven
116–134 ms frames each contained 14,300–15,100 mutex sleeps and 57–64 ms of summed hand-over time. In a match the
mean was 0.18 mutex sleeps per frame. The supplied baseline did not identify the GPU, driver or commit. Compare the same
route at zero and a positive budget. Fewer sleeps together with shorter entrance frames would support the change.
More polling time with similar frame times would show extra CPU work without a demonstrated pacing benefit.

### Address arbiter

`svcWaitForAddress(addr, type, value, timeout)`: type 0 waits if `*addr < value`, type 1 decrements and waits if it
was less, type 2 waits if `*addr == value`, type 3 waits if the 64-bit `*addr == value` (8-byte aligned; Switch 2).
`svcSignalToAddress(addr, type, value, count)`: type 0 signals, type 1 increments if equal then signals, type 2
modifies by the number of waiters then signals; with count <= 0 and waiters, type 2 stores `value - 2` (mesosphere;
mkw-recomp stored `value - 1`, a difference nxnative's notes also record).

### Wait counters

Horizon arbitrates the same guest mutex and grants it to the selected waiter. Its wake-up and scheduling cost on the
console is unknown. The PC counters use monotonic host time across all guest threads. The court baseline appears
under [Mutex spin](#mutex-spin). Enable `--wait-stats 1` for a profiling run, or turn on **Measure thread waits**
under Advanced, Diagnostics and restart. With the default off, the twelve wait-counter TSV fields are empty and the
log omits the wait report.

The option is off by default because the try-lock changed the uncontended path measurably. On 2026-12-11, on
Windows with an i9-11900K and RTX 5080 (driver 32.0.16.2147, GPU idle), a synthetic single-thread loop on base
`a5a83f3` with this instrumentation alternated two million uncontended lock/unlock pairs per path. Median time
per pair over eleven pairs of runs after warm-up was 9.62 ns for the original path and 11.18 ns with counters on.
In a separate comparison it was 9.63 ns for the original path and 9.79 ns with the option off.

Sleep timing starts after the thread gives up its virtual core and finishes any optional polling. It ends after the
waiter reacquires the kernel lock and a core.
Each completed sleep counts once under the SVC that began it, including a timeout or cancellation. A spurious wake
inside the wait loop adds no sleep. Immediate returns and SleepThread yields add none. A successful mutex grant
starts a second timer just before the owner signals the chosen waiter. It ends at the same point as the sleep, so
it includes the host wake, reacquiring the kernel lock and waiting for a virtual core. A process-wide-key waiter
requeued on an owned mutex still has one condition-variable sleep and contributes a hand-over if granted the mutex.

The final columns in `<log>-frames.tsv` cover completions since the previous sample at present (since the start of
frame logging for the first row). A wait spanning frames appears in full in the frame where it completes.

| Column | What it counts |
|---|---|
| `mutex_sleeps` | Completed ArbitrateLock sleeps |
| `mutex_handover_ms` | Sum of successful mutex grant-to-resume times, in ms |
| `mutex_handover_max_ms` | Longest such hand-over in this interval, zero if none |
| `kern_lock_contended`, `kern_lock_wait_ms` | Explicit kernel-lock acquisitions whose try-lock failed, and their total time from failed try to acquisition, in ms |
| `condvar_sleeps` | Completed WaitProcessWideKeyAtomic sleeps |
| `address_sleeps` | Completed WaitForAddress sleeps |
| `sync_sleeps` | Completed WaitSynchronization sleeps |
| `thread_sleeps` | Completed timed SleepThread calls |
| `mutex_spin_handovers` | Successful grants after polling, including grants found at the final locked check, with no mutex condition wait |
| `mutex_spin_timeouts` | Poll budgets exhausted followed by a mutex condition wait |
| `mutex_spin_ms` | Summed elapsed ms in polling, excluding time reacquiring the kernel lock or a virtual core |

A polling waiter that learns of an owner change or departure can sleep early. Its polling time counts even when
neither spin outcome applies. Error wakes also contribute polling time. Successful grants on either path contribute
to hand-over time and its histogram. The end-of-run report gives all three spin totals.

The end-of-run `waits:` lines give sleep count and elapsed ms per kind, kernel-lock contention, and the hand-over
count, total, maximum and histogram. The histogram's exclusive upper bounds are 8, 16, 32, 64, 128, 256 and 512 µs,
then 1, 2 and 4 ms, with a final bucket for 4 ms or more. Totals include completions after the last present, up to
the report's snapshot. The snapshot acquisition itself is excluded from the contention count. The condition variable's
implicit reacquisition of the kernel lock is included in sleep and hand-over time.

On a slow frame, a large hand-over maximum shows that at least one grantee took that long to resume after the owner
released the mutex. A large total with a small maximum points to repeated transfers. Time before the grant includes
waiting for other owners and their work. These process-wide sums can overlap across threads and mutexes, so they
cannot by themselves identify one mutex, the time spent in its critical section, or its contribution to frame time.

### Leaving guest code

`svcExitThread` and the process's exit must leave a stack of generated C frames without returning through them.
`runtime/platform/plat_jmp.h` uses the compiler's `__builtin_setjmp`/`__builtin_longjmp`: they save only the frame,
stack and resume address, and run no unwinder, so they jump over generated C (which has no unwind data of interest) on
Windows and Linux alike. mkw-recomp needed its own assembly because ucrtbase's `longjmp` unwinds and fast-fails over
frames without SEH data. A guest `setjmp`/`longjmp` (the SDK's own, lifted) goes through `runtime/cpu/sjlj.c`: a
function that calls `setjmp` runs its body through `rt_sj_owner`, which records a host jump point; the lifted
`longjmp` restores the guest registers and branches to the `setjmp` return address; `rt_dispatch` finds no function
there and asks `rt_sj_resume`, which jumps back into the owner whose range holds the address.

The exit jump target lives in host thread-local storage. A guest can close its last handle before exit or
immediately after waking from a wait. In both cases the target remains valid when the host releases the kernel
object and returns to `host_main`. The `threads` self-test closes the worker's only handle before exit and
observes the host thread end.

### The system process

(Phase 5a2.) The console's system modules run in their own processes, with their own cores and priorities. Console
server code that the SDK carries (the audio renderer's server, `audio.md#the-server`) runs here on threads of a second
process the kernel knows: `kern_sys_thread_start(entry, arg, stack_top, prio, &handle)` starts one, and
`kern_self_is_system()` tells which process the calling thread is in. Its threads get their own handles and live in
their own core set: cores 6 and 7 (mask `0xc0`, the two the application's NPDM does not give it), priorities 0 to 63.
Assumption: the audio module's NPDM is not known; its cores and priority range are chosen so its threads never take
the application's cores. Its threads share the one host process with the game, so they also share the game's
`nn::os` and heap state through the SDK's code (the console keeps them apart); what the transfer memory checks need
(another process than the owner) is kept.

## What the console does

Horizon schedules each core by priority with round-robin among equals, preempts on a timer and on wake-ups, and
migrates threads between the cores of their masks. A thread in an SVC wait is off its core.

## What we do the same and where we differ

| Subject | Same | Different, and why |
|---|---|---|
| Argument checks | priorities, cores, masks, handle counts, alignment, results | |
| Wake order | priority, then arrival | |
| Mutex and condvar words | the tag format, the waiters bit, the key written before release, the key cleared when no waiter is left | |
| Arbiter | the four wait types and three signal types, `value - 2` | |
| Mutex owner destroyed | its mutex waiters end with InvalidState | |
| Cores | six, held only while running guest code | no timer preemption: a better thread takes a core at the holder's next checkpoint, not at once; equals do not round-robin |
| Thread limit | 96 | nxnative's figure (FreeThreadCount), not measured on a console |
| IPC | the client blocks | the service runs on the client's host thread; the yield gives the core up meanwhile |
| Start | StartThread returns with the thread on the scheduler: on a core or queued for one | the creator waits for the new host thread (at most `thread-start-wait`); the console's StartThread has no such wait, its scheduler is in the kernel |

**Measured: the boot's thread-argument race.** `nnMain`'s helper at `main+0x660` builds one 24-byte argument record
on its own stack and starts six unpacker threads (`0x53` to `0x58`, one per core 0..5, priority 47) with that one
record; after the sixth start and a few file system and loader requests it clears the record (`main+0xa04`,
`main+0xa10`) and builds a `rom:/...` string in it. Each unpacker reads the record's second word and dereferences it
before its first call (`main+0xdfc`, `+0x16e8`, `+0x1a3c`, `+0x1dc0`, ...): one that reads it after the clear faults at
address 0 or at the string's bytes (`0x6d6f7208`: `08 'r' 'o' 'm'`), `lr sdk+0x149c70` (the SDK's call of the thread
function), exit 78. On the console StartThread returns with each unpacker on the scheduler and five of them on free
cores, so they read the record long before `main` reaches the clear. Here StartThread returned as soon as the host
thread was requested (`thread_start_locked`), and a host thread the system started late missed the record: about 1
boot in 50 with `ipc-yield=0` (the investigation, 2026-12-11: `build/codex/bootcrash/last.md`; 8 crashed runs, all
with `ipc-yield=0`). Earlier states: 3 of 10 boots with `ipc-yield=0` in this phase's first code (no log kept), which
is why the yield was written; 0 of 50 (2026-12-06, logs `build/logs/race-ipc-yield*.txt`).

StartThread now waits for the scheduler ([Creating and starting](#creating-and-starting)). Measured 2026-12-11
(machine of `build.md`, a 6 s boot each, `build/scratch/thread-start/`): with every new host thread held back 50 ms
(`thread-start-delay 50`), the earlier path (`thread-start-wait 0`) crashed 3 of 3 boots with `ipc-yield=0` (thread
`0x56` on core 3, `lr sdk+0x149c70`) and 2 of 2 with `ipc-yield=1`: the yield does not cover a late host thread. The
new path booted 3 of 3 and 2 of 2. Without the delay, the new path booted 60 of 60 with `ipc-yield=0` (48 `avx2`, 12
`noavx2`), no start past its bound; the first frame came at 0.39 s (median; 0.39 to 0.49) against 0.40 s (0.38 to 0.65)
for 20 boots of the earlier path, none of which crashed.

## Options

`ipc-yield` (default 1, as the console blocks a client in IPC; 0 keeps the core through requests), `thread-start-wait`
(default 1000 ms: StartThread's bound; 0 returns at once, the earlier behaviour), `thread-start-delay` (development:
every new host thread sleeps this many ms first, default 0), `timeout`, `hang`, `trace-svc` (`build.md#options`).
`wait-stats` (default off) enables the [wait counters](#wait-counters) at kernel startup.
`mutex-spin` (default 0 µs) sets the [polling budget](#mutex-spin) at the same point. It works independently of
`wait-stats`.

## How to test it

`build/bin/avx2/mtf-recomp-selftest.exe --selftest=NAME` (the gate runs them all):

| Test | Checks |
|---|---|
| `threads` | create, start, exit, priorities and their limits, core masks and their errors, thread ids, TLS (`TPIDRRO`, the TLR), waiting on a thread's end |
| `thread-start` | with every new host thread held back 60 ms (`thread-start-delay`): StartThread returns with the thread on the scheduler and after the delay; with `thread-start-wait 0` before it; with a 10 ms bound at the bound, the thread still running later |
| `mutex` | contended ArbitrateLock/Unlock across threads, hand-over order by priority, the tag and waiters bit |
| `mutex-owner-gone` | a thread exits holding a mutex; when its last handle is closed the thread blocked on it ends with InvalidState |
| `wait-stats` | Two threads on one core force eight mutex hand-overs, including a wake delayed by the busy core. Checks sleep totals for all five kinds, hand-over timing, histogram counts and interval resets. |
| `mutex-spin` | Three threads, 24 forced transfers. Checks priority, tags, waiters bit, the protected counter, deferred cancellation and off-core admission. With `--mutex-spin 200` on a multicore host it checks both spin outcomes. |
| `mutex-spin-cores` | Occupies all six application cores and queues a seventh thread on the contender's core. That thread must run before the owner releases the mutex. Repeat with `--mutex-spin 0` and `--mutex-spin 200`. |
| `condvar` | WaitProcessWideKeyAtomic with signal one and all, timeouts, the key's word after a timeout and after the signal |
| `arbiter` | the four wait types and three signal types, `value - 2`, alignment and timeout errors |
| `handles-events`, `events-cancel-debug` | waits on events, a zero timeout, CancelSynchronization's order |
| `synthetic-guest` | a tiny generated guest program (`tools/build/synth_guest.py`) that creates a thread, waits on an event and calls through `rt_dispatch` |

For the single-core fallback, start `--selftest=mutex-spin --mutex-spin 200` with the process restricted to one
logical CPU before startup. The same 24 hand-overs must complete with zero polling time, spin grants and spin
timeouts. The frame reader tests in `tests/test_gfx_tools.py` exercise enabled and disabled counters and older logs.

## What a thread costs

Each guest thread's host thread is listed at the end of a run with its CPU time, the game's name for it, its
counts of SVCs, sleeps, yields and waits (and waits that timed out), and its host stack's committed size
(`memory-budget.md#cpu-time`). The host stacks are a row of the memory account ("host stacks of the guest
threads"): 256 MiB are reserved per thread and only what the thread's deepest call chain touched is committed.

## Known problems

- No timer preemption or round-robin among equal priorities; a later phase adds them if a game depends on them.
- The boot stub's unpackers still race `main` as they do on the console: StartThread's wait removes the late host
  thread, not the race. With `ipc-yield=0` the unpacker on core 0 (`main`'s core) runs only when `main` gives the core
  up, which the console does at every IPC request (`ipc-yield=1`); no crash was seen this way (60 of 60 boots above).
- `SetThreadActivity` and `GetThreadContext3` have no handler (not reached).

## Code files

`runtime/core/kernel/kern_thread.c`, `kern_sync.c`, `kern_int.h`, `wait_stats.h`, `runtime/app/frames.c`; `runtime/platform/plat_jmp.h`;
`runtime/cpu/sjlj.c`, `sjlj.h`; `runtime/tests/test_threads.c`, `test_sync.c`, `test_guest.c`.
