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

### Address arbiter

`svcWaitForAddress(addr, type, value, timeout)`: type 0 waits if `*addr < value`, type 1 decrements and waits if it
was less, type 2 waits if `*addr == value`, type 3 waits if the 64-bit `*addr == value` (8-byte aligned; Switch 2).
`svcSignalToAddress(addr, type, value, count)`: type 0 signals, type 1 increments if equal then signals, type 2
modifies by the number of waiters then signals; with count <= 0 and waiters, type 2 stores `value - 2` (mesosphere;
mkw-recomp stored `value - 1`, a difference nxnative's notes also record).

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
| Cores | six, held only while running guest code | no timer preemption: a better thread takes a core at the holder's next checkpoint, not at once; equals do not round-robin |
| Thread limit | 96 | nxnative's figure (FreeThreadCount), not measured on a console |
| IPC | the client blocks | the service runs on the client's host thread; the yield gives the core up meanwhile |

**Measured: the boot's thread-argument race.** `main`'s boot stub starts a thread and then reuses the stack slots that
thread reads its arguments from, after `nn::ro::Initialize`'s IPC round trips. On the console those round trips block
the starting thread, so the new thread has long read its arguments. An earlier state of this phase's code crashed in 3
of 10 boots with `ipc-yield=0` (no log of that run is kept), which is why the yield was written. At the final state
(2026-12-06, machine of `build.md`): `ipc-yield=0` 0 of 50 boots crashed (40 `avx2`, 10 `noavx2`; logs
`build/logs/race-ipc-yield*.txt`), the default 0 of 10. The race is not reproduced now; the yield stays the default
because it is what the console does, not because a measurement still needs it.

## Options

`ipc-yield` (default 1, as the console blocks a client in IPC; 0 keeps the core through requests), `timeout`, `hang`,
`trace-svc` (`build.md#options`).

## How to test it

`build/bin/avx2/mtf-recomp-selftest.exe --selftest=NAME`, in both variants (the gate runs them all):

| Test | Checks |
|---|---|
| `threads` | create, start, exit, priorities and their limits, core masks and their errors, thread ids, TLS (`TPIDRRO`, the TLR), waiting on a thread's end |
| `mutex` | contended ArbitrateLock/Unlock across threads, hand-over order by priority, the tag and waiters bit |
| `condvar` | WaitProcessWideKeyAtomic with signal one and all, timeouts, the key's word after a timeout and after the signal |
| `arbiter` | the four wait types and three signal types, `value - 2`, alignment and timeout errors |
| `handles-events`, `events-cancel-debug` | waits on events, a zero timeout, CancelSynchronization's order |
| `synthetic-guest` | a tiny generated guest program (`tools/build/synth_guest.py`) that creates a thread, waits on an event and calls through `rt_dispatch` |

## What a thread costs

Each guest thread's host thread is listed at the end of a run with its CPU time, the game's name for it, its
counts of SVCs, sleeps, yields and waits (and waits that timed out), and its host stack's committed size
(`memory-budget.md#cpu-time`). The host stacks are a row of the memory account ("host stacks of the guest
threads"): 256 MiB are reserved per thread and only what the thread's deepest call chain touched is committed.

## Known problems

- No timer preemption or round-robin among equal priorities; a later phase adds them if a game depends on them.
- The boot stub's argument race depends on timing (above); it is not reproduced at the final state, with or without
  the yield, but nothing in the runtime forbids it.
- `SetThreadActivity` and `GetThreadContext3` have no handler (not reached).

## Code files

`runtime/core/kernel/kern_thread.c`, `kern_sync.c`, `kern_int.h`; `runtime/platform/plat_jmp.h`;
`runtime/cpu/sjlj.c`, `sjlj.h`; `runtime/tests/test_threads.c`, `test_sync.c`, `test_guest.c`.
