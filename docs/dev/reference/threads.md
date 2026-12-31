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

The new thread starts with its creator's FPCR (rounding, flush to zero, default NaN), as Horizon's CreateThread gives
it (mkw-recomp's commit 18c377b4 names the kernel's CloneFpuStatus); the test `threads` checks it with FZ set.

During game startup, `boot_game` asks the kernel to release the calling thread's virtual core during IPC.
One unpacker needs the same core as the main thread to read its startup record before that record is reused.
The first successful NRO mapping ends this rule. Subsequent requests follow the player's `ipc-yield` value.
The option itself never changes. The `ipc` test checks the request counters on both sides of this transition.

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

### SleepThread

`svcSleepThread` with a time gives the virtual core up, releases the kernel lock and sleeps on the host thread's own
high-resolution timer (`plat_sleep_timer`), then takes the lock and a core again. Nothing ends the sleep sooner, as on
the console: the thread is in no wait list and in no core's queue, and `CancelSynchronization` leaves its mark for the
next WaitSynchronization. A process exit ends it with every other thread. 0, -1 and -2 yield at once.

Until 2026-12-23 it was a condition wait, which Windows rounds up to whole milliseconds and to the timer resolution
some other part of the process may or may not have raised. It stays as `--sleep-timer 0` and where Windows has no
such timer (before Windows 10 1803); waits with a timeout that can be woken still use it. On Linux both ways are
absolute waits on the monotonic clock; each runtime thread asks for a timer slack of 1 µs instead of 50.

The approach is totk-pc-recomp's (MIT), without its spin for sleeps up to 1 ms: a spin per sleep, for many threads,
is processor time the game's other threads want. A stand-alone program in a process that asked for no resolution
(2026-12-23, i9-11900K, Windows 11, the PC in use; 150 to 400 sleeps each), time past the deadline:

| Asked | Timer, mean / p99 | Condition wait, mean / p99 | Timer 0.5 ms short, then spin: mean, time spun a sleep |
|---|---|---|---|
| 1.12 ms | 0.41 / 0.89 ms | 14.5 / 15.5 ms | 0.02 ms, 0.17 ms |
| 5.17 ms | 0.38 / 0.78 ms | 10.3 / 11.4 ms | 0.01 ms, 0.17 ms |
| 13.5 ms | 0.35 / 0.85 ms | 2.1 / 3.2 ms | 0.01 ms, 0.20 ms |

In the game something raised the resolution in the measured runs, so the gain there is smaller
([asked against taken](#measured-and-removed)); it is not measured yet. The end-of-run line `kernel: N SleepThread
waits ended ... late` gives it.

### The recorder's poll

The Vulkan [recorder thread](vk-backend.md#the-recorder-thread) polls for the next calls before it sleeps. The poll
lasts `--vk-recorder-poll` microseconds (default 32), the clock read every 32 pauses. It was 1024 pauses, and a pause
takes from about 10 to 140 cycles depending on the processor: 32 to 36 µs measured on the i9-11900K (about 140
cycles each), several times less on others. 0 gives the count back. The timed poll is totk-pc-recomp's (MIT, 60 µs).

`--vk-recorder-batch` is how many words of calls are published at a time: 64, or 8192 with fewer than 6 logical
processors, where the recorder is mostly asleep and each publish wakes it (totk-pc-recomp's figure; not measured here).
Whatever waits for the recorder publishes everything first, so the size changes no order. The end-of-run lines
`vk record` count the polls that ended in a sleep and the wake-ups.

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

The PC kernel indexes mutex waits by owner. Each thread holds a list of waiters for its mutexes. An unlock
selects the highest priority waiter for the exact mutex and moves any remaining waiters for that mutex to
the winner. Waiters for other mutexes stay with the old owner. Leaving a virtual core and destroying a thread
also visit just that owner's list. Process-wide keys and arbiter addresses use separate 64-bucket tables.
The full key comparison prevents an address collision from waking a thread on a different key.

All lists stay under the kernel lock. Each waiter carries its next pointer and the incoming link for
constant-time insertion and removal. An arrival number breaks ties at equal priority and survives a transfer
between lists, including a condition signal that finds the mutex held. The original timeout also stays in
force. A timeout unlinks the waiter before it tries to regain a virtual core, since that request itself can
sleep and release the kernel lock. `mutex-queues` exercises two locks held by one owner, three equal-priority transfers and the waiters
bit. `condvar` and `arbiter` exercise colliding addresses. See the
[comparisons](../../research/pool-mirrors-old-and-totk.md#wait-queues-during-the-entrance).

### Mutex spin

After a successful mutex grant, the new owner may still be polling or returning to the kernel lock.
While its polling flag is set, new contenders can use their configured `--mutex-spin` budget just as
transferred waiters can keep polling. This closes a window where a new arrival could go to sleep
even though the winner was already awake. The grant, wait kind and polling flag are checked together
under the kernel lock. The window closes when the owner clears its polling flag.

`--mutex-spin-handoff 1` (experimental, default 0) also allows one new contender to poll while a
sleeping winner returns from a host wait, provided the winner has no pollers yet. That window ends
when the winner clears its wait kind. A zero budget, a sleeping owner without a grant or a single-core
machine keeps the ordinary sleep path. With `--wait-stats 1`, the `mutex owner resuming` line counts
both kinds of extra polls and how many completed without a condition wait.

During a grant, `hand_over` moves the remaining waiters on that mutex to the winner's list.
When both the winner and the transferred waiter are polling, the latter keeps its original deadline.
The winner's polling flag stays set until it reacquires the kernel lock, including the time it takes
to return to that lock. A transfer to a sleeping winner ends the poll unless `mutex-spin-handoff`
is enabled. The transfer records continuing pollers on the new owner under the kernel lock.
Only the waiter's own host thread can start a poll. A sleeping waiter still receives its condition
signal when granted the mutex. An owner giving up its virtual core ends the polls. Both modes use
the same priority, arrival and grant rules.

The [Academy clay measurements](../../research/pool-mirrors-old-and-totk.md#longshot-on-pc) include two
126-second runs with this option and a 50 µs budget. The longest entrance intervals were 81.3 and 79.2 ms.
One presentation slot was lost during the match in each run. A single GPU and one route leave the
trade-off on other hosts open.

**Transferring active waiters.** On 2026-12-17, Windows 11, Core i9-11900K, RTX 5080 driver 621.47,
working tree based on `05e3664`, Academy clay Free Play at native 2560×1440 with SMAA High, a
50 µs budget and the developer overlay. Each 126 s run used copies of the same settings, save and
warm cache. Wait counters were off. The interval is the difference between consecutive `shown_ms`
values. The entrance covers 11.5 s from the first court viewport correction, followed by 30 s
of play. The mean covers the seven longest entrance intervals, including any presentation stalls.

| Polling policy | Low latency | Mean of seven (ms) | Worst entrance (ms) | Match FPS | Worst match (ms) |
|---|---|---:|---:|---:|---:|
| End on transfer, handover off | Auto | 104.50 | 122.64 | 60.00 | 27.83 |
| End on transfer, one new poll on handover | Auto | 76.32 | 94.84 | 58.75 | 441.15 |
| Continue on every transfer, handover on | Auto | 68.26 | 84.09 | 57.81 | 432.77 |
| Continue on every transfer, handover on, repeat | Auto | 141.92 | 401.43 | 59.97 | 24.14 |
| Continue on every transfer, handover on | Off | 62.30 | 91.04 | 59.99 | 21.83 |
| Continue for polling winners, handover off | Auto | 102.94 | 120.37 | 59.98 | 20.58 |
| Continue for polling winners, handover off | Off | 98.76 | 131.62 | 60.00 | 21.80 |
| Continue on every transfer, handover on | Off | 66.10 | 90.75 | 59.99 | 22.64 |

The first and fourth rows used the same binary in succession. All three runs with handover
polling and automatic low latency had a gap above 400 ms. In the repeat, presentation took
about 185 ms after GPU completion on frame 5199. On frame 5204 the presenter observed completion
397 ms after recording, with 1.5 ms of measured GPU work. The gap changed position between runs.
With the switch off and the 50 µs budget, keeping existing pollers for a polling winner changed
the seven-interval mean by only 1.56 ms. This single comparison cannot distinguish that difference
from normal variation. A clean configuration with a zero budget still sleeps immediately.

The last two runs used the final binary after the build checks finished. Only the handover
switch changed. Neither match had an interval above 25 ms. Handover polling reduced the mean
of the seven longest entrance gaps by 33% in this pair. Both runs also showed long gaps during
the opening video, outside the table's windows. With the switch off, frame 456 took 352 ms
in the presentation submit. With it on, frame 196 had an 883 ms interval. The presenter observed
completion 882 ms after recording, [at least 869 ms after publication](vk-present.md).
GPU work took 0.8 ms. The previous run with both handover polling on and low
latency off had no such pause. The cause remains open. Handover polling stays opt-in.

Horizon takes a mutex waiter off its core and transfers ownership to the best waiter on unlock. The PC keeps that
queue, priority and arrival order, the tag and waiters bit, and the transfer of the remaining waiters to the new
owner. The kernel uses the waiters' current priorities. It has no priority donation. A cancellation during
ArbitrateLock stays pending for the next blocking WaitSynchronization. ExitThread runs on the exiting thread itself.

`--mutex-spin N` (Advanced → System, **Mutex spin time**) sets a 0–200 µs budget at startup. Zero takes the original
condition wait immediately. With a positive budget, the waiting host thread gives up its virtual core before
polling. A seventh runnable thread can use that core even if the mutex owner needs the seventh thread to make
progress. Every grantee takes a virtual core through the usual scheduler before returning to guest code.

Under the kernel lock, a nonnegative `cur_core` identifies an owner to which the virtual scheduler has assigned a
core. The host OS can still deschedule that thread. With handoff polling off, the owner must have a core
or be the polling winner of a successful grant. Startup must have found at least two physical cores
available to the process. Missing topology information falls back to sleep. An owner
giving up its core ends polling for its affected waiters. Each poll checks the
wake flag and executes the x86 PAUSE instruction. Every 16 pauses it checks the monotonic clock. Host preemption
can extend the elapsed time beyond the budget. The waiter always checks for a grant under the kernel lock before
entering the condition wait. [Kernel lock order](../../../runtime/core/kernel/README.md#lock-order)

Measured in the game on 2026-12-12: Windows 11 Pro 10.0.26200, i9-11900K (8 cores, 16 threads), RTX 5080, NVIDIA
621.47, `avx2`, branch `sched-convoy` at `3dba816`, the court route of [Measurements](#measurements) with its options
and `--wait-stats 1`, 127 s a run. The machine averaged 3.9 % CPU (at most 13.3 %) over the two minutes before the
first pair and 1.4 % (2.4 %) before the last, and was held for these runs alone. The runs alternated.

| Run | `--mutex-spin` | Entrance frames over 100 ms (ms) | Mean | Worst | Mutex sleeps / long frame | Spin hand-overs / long frame | Match frames over 25 ms |
|---|---|---|---|---|---|---|---|
| s0a | 0 | 117 126 114 115 119 124 130 | 120.7 | 130.2 | 14,393 | | 2 |
| s50a | 50 | 119 121 111 104 111 107 123 | 113.7 | 123.3 | 8,987 | 4,855 | 2 |
| s0b | 0 | 121 126 124 126 122 124 132 | 125.0 | 132.1 | 14,898 | | 0 |
| s50b | 50 | 107 118 105 100 100 104 114 | 106.9 | 117.7 | 9,122 | 4,716 | 4 |
| s0c | 0 | 123 131 122 119 126 124 136 | 125.9 | 136.1 | 14,894 | | 0 |
| s50d | 50 | 110 122 106 105 102 107 109 | 108.7 | 121.8 | 9,100 | 4,880 | 1 |
| s0d | 0 | 116 126 120 117 120 124 134 | 122.4 | 134.4 | 14,747 | | 5 |

A fourth 50 µs run (s50c: mean 114.7, worst 127.2) is left out: another measurement started a game during it.
At 50 µs a third of the sleeps become polled hand-overs, at about 10 ms of polling a long frame; each long frame is
12 to 17 ms shorter, and the two sides' ranges do not overlap. Every run still has the same seven frames over
100 ms. The match is the same (mean 16.7 ms, 0 to 5 frames over 25 ms either way), and so is the process CPU (105.6
to 114.1 s a run). The option stays as it is, default 0: it shortens these frames without making them good.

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
`bead62a` with this instrumentation alternated two million uncontended lock/unlock pairs per path. Median time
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
| `unlock_grants` | ArbitrateUnlock grants whose chosen waiter resumed in this interval |
| `mutex_request_to_grant_ms` | Sum from each owner's ArbitrateUnlock entry, before taking the kernel lock, to the grant |
| `mutex_grant_to_lock_ms` | Sum from each grant to its waiter back under the kernel lock, including host wake-up or polling |
| `mutex_lock_to_core_ms` | Sum from that point until the waiter has a virtual core |

These three durations refer to the same completed transfers. Divide a column by `unlock_grants` to get its
mean per transfer. A release in a condition-variable wait does not enter these four columns.

With wait statistics enabled, `<log>-grants.tsv` samples every 64th completed unlock grant. It records the
host thread ID, guest mutex address, and the absolute monotonic timestamps at grant and reacquisition of the
kernel lock. The frame column identifies the next drain of the sample buffer. Use the frame clock origin in
the log for precise frame boundaries. On Windows these timestamps are QPC converted to nanoseconds. A frame
can drain up to 512 samples; excess samples are counted in the log. Samples can be joined to the thread's
ETW ReadyThread and CSwitch events to distinguish runnable time from running time.

On 2026-12-14, Windows 11 / i9-11900K / RTX 5080 (621.47), a working build based on `954ee9d` ran the Academy
clay entrance with 50 µs polling, split host reservations, 1440p and the developer overlay. A 16 s WPR system
trace captured ProcessThread, CSwitch and ReadyThread events, without stacks. The six priority-42 recording
workers were identified by OS thread ID in the run's CPU table. In the seven guest frames over 100 ms, 1,569
sampled grants belonged to the same guest mutex. For each grant, intersect the interval from `grant_ns` to
`locked_ns` with its thread's ETW states (raw QPC ticks converted at the ETL header frequency). Treat a
switch out into a wait as waiting, ReadyThread as ready and a switch in as running. A preempted runnable
thread counts as ready. Discard an interval with incomplete states or a non-running end.

| Grant to reacquiring the kernel lock, 1,568 complete intervals | Mean per grant | Share of elapsed time |
|---|---:|---:|
| Waiting | 0.486 µs | 12.2% |
| Ready, waiting for host CPU | 2.671 µs | 67.1% |
| Running | 0.824 µs | 20.7% |

The mean was 3.981 µs. Of these intervals, 981 included a switch in and 21 included a further switch out
to a wait after running. One sample failed the state coverage check. ETW reported zero events and buffers
lost, and the runtime reported no sample overflow. The running part can include polling and reacquiring
the lock. A trace with stacks would be needed to attribute those instructions. This is a scheduling profile
of the instrumented entrance, not a measurement of uninstrumented FPS.

The earlier port's installed Windows 1.1.1 game build ran the same Academy clay route on this machine on
2026-12-14, with its own copied profile and pipeline cache. Its scheduling and presentation trace wrote CRIT
events over frames 4400–5680. A WPR trace spanning the entrance captured the same kernel scheduling events.
Match successful mutex wakes of the six priority-42 recording workers to their OS state at that timestamp.
For v2 use the existing one-in-64 grant sample. Use the full 11.5 s from each port's court marker, independent
of which frames exceeded 100 ms. Both ETLs reported zero lost events or buffers.

| Entrance measurement | Earlier port | v2 (50 µs owner-aware polling) |
|---|---:|---:|
| Worker grants observed | 55,776 | 1,569 |
| Worker already running at grant | 63.6% | 40.0% |
| Ready to next switch in, mean for positive observed waits | 4.36 µs | 4.28 µs |
| Idle thread on the eventual logical processor during that ready time | 71.1% | 85.6% |
| Another recording worker on that processor | 27.2% | 12.9% |

Taking every 64th old worker grant gives 62.7% already running (871 samples). The old trace records all worker
wakes from the lock state; v2 samples completed ArbitrateUnlock grants system-wide before filtering by worker.
These separate instrumented runs explain a difference in how often a worker needed dispatch. They do not
establish its cause. Idle time here is on the logical processor where that waiter actually resumed; it does
not establish whether Windows could dispatch it there sooner.

On the same 1440p route, three paired runs tested restricting the 50 µs polling budget to the next waiter
in priority/FIFO order for each mutex. The control used the existing owner-on-core rule. The six runs shared
one binary, with recording off for the wait samples and an index-binding counter active in both modes.
Run order was control/trial, trial/control, control/trial. The table covers the first 11.5 seconds on court.

| Entrance measurement | Control (pairs 1 / 2 / 3) | Next waiter only (pairs 1 / 2 / 3) |
|---|---|---|
| Frames over 100 ms | 3 / 5 / 5 | 7 / 6 / 7 |
| Mean of the seven longest frame intervals (ms) | 104.9 / 105.2 / 105.5 | 115.7 / 107.2 / 109.8 |

All six runs had zero expired or replaced presentation slots over the following 33 seconds of play.
The existing polling policy is retained because restricting it increased long frames in every pair.

On 2026-12-14, Windows 11, i9-11900K, RTX 5080 (621.47), Academy clay Free Play at 2560×1440 on the working
build based on `954ee9d`: seven entrance frames over 100 ms contained 99,378 completed unlock grants. The
three means were 0.302 µs (request to grant), 3.575 µs (grant to waiter back under the kernel lock) and
0.041 µs (kernel lock to virtual core), using a 50 µs polling budget and split host reservations. Host
wake-up and reacquisition are combined in the middle figure. These are sums over threads divided by grants,
not times that can be added to a frame's wall clock. A waiter still polling observes the atomic grant and
checks it under the lock before sleeping, so the owner can omit the host condition signal in that case.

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

### The process priority

Windows gives a core to the highest priority thread that is ready. With other programs keeping every core busy at the
same priority as the game, each of the game's threads waits its turn, and a picture needs several of them one after
the other. While the game's window has the keyboard focus the whole process runs above normal
(`ABOVE_NORMAL_PRIORITY_CLASS`), and at normal as soon as the focus leaves (`plat_priority_policy`, in
`plat_win32_window.c` beside the focus's count). Raising only the threads that draw gained about half as much: the
game's own threads still waited (`../../research/match-frame-rate-20261222.md#every-core-busy`). A class the player
set (Task Manager, a shortcut) is left alone. `cpu-priority`: `focus` (default), `normal`, `always` (measurements in a
window without the focus). Not done: high or real-time, which can starve the system's own input and sound threads.

On Linux an ordinary user cannot go above normal (a nice value under 0 needs a privilege), so nothing is asked for.
Self-test: `cpu-priority` (a window given and taken the focus).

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

`ipc-yield` (default 1, 0 keeps the core through requests after unpacking), `thread-start-wait`
(default 1000 ms: StartThread's bound; 0 returns at once, the earlier behaviour), `thread-start-delay` (development:
every new host thread sleeps this many ms first, default 0), `timeout`, `hang`, `trace-svc` (`build.md#options`).
`cpu-priority` (default `focus`): [the process priority](#the-process-priority).
`sleep-timer` (default 1): [SleepThread](#sleepthread). `vk-recorder-poll` (default 32 µs) and `vk-recorder-batch`
(default 0, automatic): [the recorder's poll](#the-recorders-poll).
`wait-stats` (default off) enables the [wait counters](#wait-counters) at kernel startup.
`mutex-spin` (default 0 µs) sets the [polling budget](#mutex-spin) at the same point. It works independently of
`wait-stats`. The optional `mutex-spin-handoff` switch (**Poll during mutex handover**) needs a nonzero
budget. Both settings take effect after restart.

## How to test it

`build/bin/avx2/mtf-recomp-selftest.exe --selftest=NAME` (the gate runs them all):

| Test | Checks |
|---|---|
| `threads` | create, start, exit, priorities and their limits, core masks and their errors, thread ids, TLS (`TPIDRRO`, the TLR), waiting on a thread's end |
| `thread-start` | with every new host thread held back 60 ms (`thread-start-delay`): StartThread returns with the thread on the scheduler and after the delay; with `thread-start-wait 0` before it; with a 10 ms bound at the bound, the thread still running later |
| `sleep-thread` | SleepThread on the timer and on the condition wait: never early, the core lent to a queued thread meanwhile, a cancellation left for the next wait, 0 / -1 / -2 as yields; the median lateness on the timer under 2 ms |
| `vk-record-poll` | the recorder's poll lasts the time asked for and ends at once on a new head |
| `mutex` | contended ArbitrateLock/Unlock across threads, hand-over order by priority, the tag and waiters bit |
| `mutex-owner-gone` | a thread exits holding a mutex; when its last handle is closed the thread blocked on it ends with InvalidState |
| `wait-stats` | Two threads on one core force eight mutex hand-overs, including a wake delayed by the busy core. Checks sleep totals for all five kinds, hand-over timing, histogram counts and interval resets. |
| `mutex-spin` | Three threads, 24 forced transfers. Checks priority, tags, waiters bit, the protected counter, deferred cancellation and off-core admission. With `--mutex-spin 200` on a multicore host it checks both spin outcomes. |
| `mutex-transfer` | Models a priority grant with a polling waiter and a sleeping waiter remaining. Checks both handover modes, the waiters bit and cancellation of polling when the new owner leaves its core. Run with `--mutex-spin-handoff 0` and `1`. |
| `mutex-queues` | Two mutexes held by the same thread, equal priorities, FIFO transfers and independent waiters bits. |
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

## Measurements

The three scheduling options of this table (`priority-inherit`, `preempt-disable`, `async-preempt`) were measured
on branch `sched-preempt` and are **not in this tree**: none changed the numbers, so they were not merged (the
project's rule for an option without effect). Mentions of them below describe that branch.

The three scheduling options on the court's entrance, 2026-12-11. Windows 11 Pro 10.0.26200, i9-11900K (8 cores, 16
threads), RTX 5080, NVIDIA 621.47, `avx2`. The runtime was the commit that added this section, on branch
`sched-preempt`, built before its log line for slow refused stops was added. The route is a scratch script (not in git, it
drives a copy of a save): Free Play to a court and a CPU match. The options were `--gpu vulkan --gamepads 0
--wait-stats 1 --perf-monitor off --window 0` (the picture drawn off-screen), for 127 s.

Before and after each run, no other game process and no compiler was running ("quiet"). The configurations alternated:
odd rounds ran none, `priority-inherit`, `preempt-disable`, `async-preempt`, then all three; even rounds ran them in
reverse. A frame's time is the interval between two of the game's presents (`frames.tsv`). Tc is the first `past this
device's limits` line after 60 s: the cut to the court. The entrance is [Tc+0.3, Tc+11.5) and the match
[Tc+11.5, Tc+44.5). The 1% low is the mean of the match's slowest 1% of frames.

| Run | Options | Entrance frames over 100 ms (ms) | Worst | Mutex sleeps / long frame | Hand-over ms / long frame | Match mean / 1% low (ms) |
|---|---|---|---|---|---|---|
| base-1 | none | 114 123 112 119 116 116 127 | 126.8 | 14,365 | 57.7 | 16.67 / 19.5 |
| base-2 | none | 131 140 131 131 130 131 144 | 144.5 | 15,735 | 64.8 | 16.68 / 20.2 |
| base-3 | none | 133 145 127 131 135 136 147 | 147.2 | 15,630 | 67.6 | 16.70 / 21.0 |
| inh-1 | inherit | 123 127 119 120 120 123 134 | 134.1 | 14,873 | 61.9 | 16.70 / 21.6 |
| inh-2 | inherit | 122 122 121 123 116 119 125 | 124.8 | 14,572 | 59.9 | 16.68 / 20.1 |
| inh-3 | inherit | 123 139 124 129 137 206 180 | 206.5 | 14,935 | 71.0 | 16.71 / 21.9 |
| dis-1 | disable | 125 130 123 130 124 128 142 | 141.8 | 15,205 | 64.3 | 16.68 / 19.9 |
| dis-2 | disable | 124 131 126 123 118 120 131 | 131.3 | 15,075 | 62.5 | 16.75 / 24.3 |
| dis-3 | disable | 126 149 124 126 130 126 141 | 148.7 | 15,340 | 64.8 | 16.71 / 21.5 |
| asy-1 | async | 116 131 114 114 119 121 130 | 131.4 | 14,449 | 59.6 | 16.68 / 20.0 |
| asy-2 | async | 122 138 125 145 125 125 136 | 145.5 | 14,933 | 65.2 | 16.72 / 23.7 |
| asy-3 | async | 132 129 123 122 130 121 135 | 135.4 | 14,561 | 61.0 | 16.69 / 21.8 |
| all-1 | all three | 125 139 129 123 131 131 141 | 141.3 | 15,474 | 65.5 | 16.67 / 18.9 |
| all-2 | all three | 118 127 118 119 119 116 129 | 129.2 | 14,788 | 60.6 | 16.67 / 22.4 |
| all-3 | all three | 123 135 126 121 125 128 139 | 139.1 | 15,053 | 63.0 | 16.67 / 22.1 |

Every run ended with exit code 0 and no device lost, and its last picture (frame 6700) shows the match being played.
The cut itself is one frame of 241 to 359 ms in every run. In asy-3 the load ended 3 s later. The route's button
presses fall at fixed times, so its entrance ran 3.7 s longer and its last three long frames fell after Tc+11.5. With
the fixed windows that run counts 4 frames, with a match 1% low of 39.5 ms. Its row uses [Tc+0.3, Tc+15.5) and
[Tc+15.5, Tc+48.5). The opponent differs from run to run.

- Every run has the same seven long frames, at nearly the same points of the entrance. Within one configuration the
  worst frame spreads as much as between configurations (none: 126.8 to 147.2 ms). No option takes a frame under
  100 ms, and none moves the sleeps (14,365 to 15,735) or the hand-over time (57.7 to 71.0 ms) per long frame.
- In inh-3, the 206.5 ms frame holds one hand-over of 5.3 ms, a host wake-up late. Its 2 raised priorities cost
  nothing measurable.
- The options barely act during the entrance. Inheritance raised a priority 288 to 300 times over the 11 s, 0 to 2
  per long frame, and spent 0.05 ms computing them. The convoy's waiters are almost never better than the owner.
  The preemption-disable count deferred no request and SVC 0x36 gave up no core, in any run, over the whole run.
  Asynchronous preemption interrupted no thread during the entrance and refused at most one stop.
- Asynchronous preemption's 165 to 267 interrupts per run happen at boot and during the court's load. Its cost there
  is 200 to 782 ms of stopped holders per run, with the kernel lock held ([Known problems](#known-problems)). asy-3
  had both the most of it (772 ms) and the slowest load (62 frames over 40 ms). Other runs show the same spread
  without the option (base-2: 33 frames).
- Two diagnostic runs with the slow-stop log were made after the series. sp-asy-diag (quiet before and after)
  presented only 6,433 frames in 127 s, against 7,253 to 7,470 for the others. From the cut on it ran at 30 to 43
  frames a second, with command recording at 16.6 ms per frame against 8.6 to 8.8 ms, at the same GPU time. The cause
  was not found. sp-asy-diag2, with the same executable, presented 7,253 frames; it was quiet before and another
  worktree's compilers ran after it.

The long frames remain bound by the mutex hand-over, about 15,000 host sleeps and 60 ms per frame. None of the three
options engages there. In this runtime, they do not explain the earlier port's 80 to 94 ms entrance frames. The
earlier port's own switches are measured in [the next section](#the-entrance-convoy-against-the-earlier-port).

### The entrance convoy against the earlier port

Measured 2026-12-12 on the machine and route above, branch `sched-convoy`. The diagnostic runs used a temporary
per-mutex and per-function counter, now removed; the same counter was added to a scratch copy of the earlier port
(the owner's previous runtime, from totk-pc-recomp). The earlier port ran with the owner's own settings. Its frame
time is the interval between the game's present calls, the same quantity as `frames.tsv` here.

**What the long frames are.** One guest mutex carries them: the lock of the game's allocator for NVN command memory.
The game records command buffers on six worker threads (priority 42, core mask 0x3f). Each of them asks for more
command memory through the NVN memory callback, which takes a chunk twice the size of the last one under that lock.
When a recording is done, the game frees the chunks one by one, taking the lock once per chunk. In a long frame here:

| Quantity, per long frame | This runtime | Earlier port |
|---|---|---|
| Mutex sleeps (ArbitrateLock) | 14,300–15,900 | 6,230–15,460 per burst (a burst can span two frames) |
| Sleeps per worker | three workers 4,400–5,500, two about 300, one 24 | spread over all six |
| Lock held, average | 2.8–4.9 µs | 3.2–6.1 µs |
| Grant to the waiter holding the kernel lock again | 4.2–4.6 µs | 0.8–2.4 µs |
| Kernel lock to a virtual core | 0.05 µs | not measured |
| Hand-overs under 1 µs | 20–25 % | 60–75 % |
| Long frames (game present to present) | 121–158 ms | 61–83 ms |

Counted per cut-scene with a function counter, both ports do the same guest work: 10,631 against 9,588 chunk
allocations, 5,749 against 6,350 free passes, 11,365 against 13,552 callbacks, about 20,000 lock acquisitions. This
runtime sleeps on 70–75 % of them, the earlier port on about 45 %. Its kernel is built the same way: ArbitrateLock
and ArbitrateUnlock under one kernel lock (an SRW lock), one condition variable per thread, an infinite wait,
ownership handed to the best waiter, the virtual core given up before the wait. A hand-over under 1 µs catches a
waiter that has not yet gone to sleep in the host; the rest pay a host wake-up of about 4–5 µs each, and the waiters
queue behind each other (a lock convoy). Why the earlier port's waiters are caught awake more often is **not found**.

Switched one at a time, none of these is the cause:

| Candidate | Run | Result |
|---|---|---|
| 1 ms timer resolution (`timeBeginPeriod`, the earlier port's default) | earlier port with it off | same bursts, worst 82 ms, no frame over 100 ms |
| Power throttling opt-out (EcoQoS, always on in the earlier port) | this runtime with it on | long frames 137–158 ms, 15,865 sleeps, 20 % under 1 µs |
| The foreground window (the earlier port takes the focus) | earlier port never activated; this runtime `--window 1 --window-focus 1` | earlier port: bursts 6,230–15,457, 65–75 % under 1 µs, worst 82.7 ms; here: 141–152 ms, 15,497 sleeps, 20 %, 4.55 µs |
| NVN command-memory accounting (each record counted as 8-byte words here, the console's sizes there) | function counter, above | the same number of callbacks and allocations |
| SleepThread rounding | timed sleeps per long frame | about 25, on other threads |
| Guest memory committed on a fault | commits during the entrance | 1 to 5 ([Memory](memory.md#physical-memory)) |

#### Asking for command memory only once

Since 2026-12-23 a command buffer calls the game's memory callback for command memory only when it has none
(`nvn_cmdbuf_account`, `runtime/gfx/nvn/nvn_cmdbuf.c`). Until then it called at each full chunk, as the console does,
although the commands are recorded in host memory and never in the game's. Each call takes the allocator's lock, and
so does each chunk freed later. The rule is mkw-recomp's (MIT, `runtime/gfx/nvn/api/nvn_api_cmd.c`). The table of
candidates above missed it because both ports called back equally often.

| Two runs each, the heavy red court, 2026-12-23, `8eefac9` + working tree | Callback at each full chunk | Only without memory |
|---|---|---|
| Mutex sleeps in the load | 106,233 and 108,019 | 7,737 and 6,990 |
| Frames of 115–141 ms at the court's entry | in both | none in the second run; three long frames in the first, which did not come back |

`GetCommandMemoryUsed` stays at the chunk's size once it is full. The game only subtracts two readings of it around a
recording and stores the difference; no use of that difference was found in its graphics code. Control memory keeps
the console's rule, since a handle's lifetime depends on it. Self-test: `gfx-nvn-memory-callback`.

#### Measured and removed

Temporary switches built for these runs, each removed because it did not shorten the long frames:

- The 1 ms timer resolution and the power-throttling opt-out, as the earlier port does them (numbers above).
- Waiters that poll whatever the owner does (50 µs, one run) remove the host wake-ups: 97 % of hand-overs under 1 µs
  (0.22 µs), 67 mutex sleeps in the whole entrance. The frames got worse: 15 over 100 ms (worst 814 ms), and the run
  presented 6,406 frames against about 7,400, because six polling workers take host CPU from the owners.
- Committing alias pages when they are mapped, as the earlier port does: [Memory](memory.md#physical-memory).

What `--mutex-spin` does here: [Mutex spin](#mutex-spin).

SleepThread, asked against taken, one run, 28,546 sleeps (Windows rounds a wait up to whole milliseconds and the
kernel lock is taken again after it):

| Asked | Sleeps | Asked, average | Taken, average |
|---|---|---|---|
| under 100 µs | 5 | 66 µs | 836 µs |
| 100 µs – 1 ms | 36 | 471 µs | 1,319 µs |
| 1–2 ms | 111 | 1.12 ms | 1.91 ms |
| 2–5 ms | 464 | 3.81 ms | 4.55 ms |
| 5–10 ms | 25,549 | 5.17 ms | 5.76 ms |
| 10–17 ms | 4,078 | 13.5 ms | 14.2 ms |

## Known problems

- Until 2026-12-23 the players' entrance had about seven frames of 120 to 160 ms: a lock convoy on the game's
  command-memory allocator. The callbacks that fed it are gone
  ([one callback](#asking-for-command-memory-only-once)); the first run after the change still had three long frames,
  cause not found. Why the earlier port catches more waiters awake was not found either.
- No timer preemption or round-robin among equal priorities; a later phase adds them if a game depends on them.
- On 2026-12-17 a run with `ipc-yield=0` and the default StartThread wait hit the startup race on core 0
  at 0.326 s. After the [startup IPC change](#creating-and-starting), 12 short boots and a full match route
  reached the game module with the same profile on Windows, i9-11900K, RTX 5080 driver 621.47, working tree
  based on `05e3664`. The full run released the core during 74 of 41,144 IPC requests. The startup record
  still belongs to the game, so this test cannot rule out every scheduling race.
- `SetThreadActivity` and `GetThreadContext3` have no handler (not reached).

## Code files

`runtime/core/kernel/kern_thread.c`, `kern_sync.c`, `kern_int.h`, `wait_stats.h`, `runtime/app/frames.c`; `runtime/platform/plat_jmp.h`;
`runtime/cpu/sjlj.c`, `sjlj.h`; `runtime/tests/test_threads.c`, `test_sync.c`, `test_guest.c`.
