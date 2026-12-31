# The kernel

## What it is

The part of Horizon the game's process talks to directly: the SVC instructions (`svc #n` in the lifted code), the
process the loader created, handles and kernel objects, events, the system tick, IPC to system services, and what
happens when guest code crashes. It sits in `runtime/core/kernel/` above `runtime/platform/` (the operating system)
and below `runtime/sdk/` (the services). Threads, cores and the synchronization SVCs have their own page
(`threads.md`), as does memory (`memory.md`).

## How it works

### The process

The boot reads the main module's NPDM (`runtime/core/loader/npdm.c`) and gives the kernel what the console's loader
would: program id `0400d4201c6ea000`, main thread priority 44 on core 0 with a 1 MiB stack, priorities 28..59, core
mask `0x3f` (six cores), a handle table of 512 entries, 46 allowed services. `kern_run_main` creates the main thread
and waits; every way out of the process goes through `kern_exit_process(code, why)`, which logs the reason, runs the
exit hook (the end-of-run report) and ends the process with that code (`build.md#running` lists the codes).

### The SVC table

`rt_svc(cpu, n)` is what the generated C calls for `svc #n`. One row per SVC the game's code contains (57 rows, from
the phase 1 survey): number, name, handler. The handler decodes the registers as the Horizon AArch64 ABI defines them
(arguments in `x0..x7`, result in `w0`, outputs in `x1..`). A row without a handler (13 rows:
SendAsyncRequestWithUserBuffer, ReturnFromException, SetThreadActivity, GetThreadContext3, CreateSession,
AcceptSession, ReplyAndReceive(WithUserBuffer), CreateCodeMemory, CreateSharedMemory, CreatePort, ConnectToPort,
`0x80`) is a fatal error that names the SVC and the guest caller (exit 74). Every SVC
reached is counted; the first call of each is logged with its caller (`svc: first 0x29 GetInfo from 0x7000f80d18
(sdk+0x180d18)`).

### Results

Kernel results are Horizon's: `(description << 9) | 1`, named as Atmosphère names them (`runtime/core/base/result.h`:
`InvalidSize 0xca01`, `InvalidAddress 0xcc01`, `InvalidCurrentMemory 0xd401`, `InvalidHandle 0xe401`,
`TimedOut 0xea01`, `Cancelled 0xec01`, ...). Service results are each service's own module.

### Handles

Handle values are Horizon's: `linear id << 15 | slot` (the first is `0x8000`), never 0; the pseudo handles
`0xffff8000` (current thread) and `0xffff8001` (current process) are accepted where Horizon accepts them. The table
is as large as the NPDM's HandleTableSize (512); a full table returns OutOfHandles. Objects are reference counted: a
handle holds one reference, a waiting thread holds one while it waits, so closing a handle another thread waits on is
safe.

### Events

An event is two objects, as on the console: the writable side (SignalEvent, ClearEvent) and the readable side
(WaitSynchronization, ResetSignal, ClearEvent). `CreateEvent` returns one handle of each. Services create events for
the game (applet messages, the time service's events) and hand the readable side over as a copy handle.

### Shared memory

A shared memory object holds its bytes in host memory. `MapSharedMemory` maps a view at the guest's address in the
map region; each view is a copy of the object's bytes, and a host write (`kern_shmem_write`, the service that owns the
object) updates the object and every view. `UnmapSharedMemory` checks as mesosphere's `KSharedMemory::Unmap` does: a
size other than the object's (in pages) is InvalidSize; no view of this object at that address is
InvalidCurrentMemory. A view the guest may only read is write-protected on the host, so a host write makes its pages
writable and read-only again; a service that writes many times in a row brackets the run with `kern_shmem_batch`,
which changes the protection once for the whole run (hid's sampler: about a hundred writes a round, 250 rounds a
second). The one shared memory the boot maps is the time service's (`services.md#the-time-shared-memory`),
read only.

### Transfer memory

`runtime/core/kernel/kern_transfer.c` (phase 5a2). A process lends a range of its own memory to another process,
which maps it: the game lends the audio renderer's work buffer to the server, which runs in the system process
(`threads.md#the-system-process`). The checks and their order are mesosphere's (`svc_transfer_memory.cpp`,
`kern_k_transfer_memory.cpp`, read for behaviour):

- `svcCreateTransferMemory(addr, size, perm)` (0x15): address 4 KiB aligned (InvalidAddress), size aligned and not 0
  (InvalidSize), no overflow (InvalidCurrentMemory), the owner's permission None, R or RW (InvalidNewPermission);
  the pages are locked with that permission (`memory.md#transfer-memory`) and a handle is returned in `x1`. Only
  None is implemented (the one the game uses); R or RW, where the owner keeps using the pages, is a fatal error
  naming it.
- `svcMapTransferMemory(handle, addr, size, perm)` (0x51): alignment, size and overflow as above; a permission other
  than None, R or RW is InvalidState; a handle of another kind is InvalidHandle; the owner itself cannot map it
  (InvalidHandle: only another process can on the console); the size must be the object's (InvalidSize); the
  permission must be the one the owner kept (InvalidState); already mapped is InvalidState. The mapping is read-write,
  state Transfered, in the stack or map region (InvalidMemoryRegion otherwise).
- `svcUnmapTransferMemory(handle, addr, size)` (0x52): no permission check; the borrower's writes go back to the
  owner's pages. Closing the object's last handle unmaps it and gives the owner its pages back.

### GetInfo

`svcGetInfo(type, handle, sub)` answers from the process (`svc.c`: core mask 0, priority mask 1, debugger attached 8
(0), random entropy 11 (four words drawn once from the host's cryptographic random source; sub > 3 is
InvalidCombination), program id 18, user exception context 20, is application 23 (1)) and from memory
(`memory.md#getinfo`: ids 2-7, 12-17, 21, 22, 28-33). An id with no answer is a fatal error naming it (exit 73). Every
call is logged with its answer.

### Time

The system tick (`CNTVCT_EL0` read by the lifted code, and `svcGetSystemTick`) counts at 31.25 MHz, the Switch 2's
frequency (`CNTFRQ_EL0` lifts to `RT_TICK_HZ`, 31,250,000; 1.1.1's `nn::os::GetSystemTickFrequency` returns the same
`0x01dcd650`), from the first read in the process: one tick is exactly 32 ns of the host's monotonic clock
(`plat_now_ns`). The console's tick counts from the console's boot.

### IPC

`svcConnectToNamedPort` and `svcSendSyncRequest(WithUserBuffer)` are served by `kern_ipc.c`: a named port is a host
service registered by `sdk/ipc` (only `sm:` is a named port at boot), a session is a kernel object, and a request is
handed to the service's handler on the client's own host thread, outside the kernel lock. With `ipc-yield` (default
on) the client gives its virtual core up while it is served, as a client blocked in IPC does on the console
(`threads.md#virtual-cores`). While [unpacking the game](threads.md#creating-and-starting) it always releases
the core, even if the player disabled yielding during play. `SendSyncRequestWithUserBuffer` checks as mesosphere does: the buffer address is page
aligned (InvalidAddress), the size is a non-zero multiple of a page (InvalidSize), the range does not wrap
(InvalidCurrentMemory). The messages themselves are `services.md`'s.

### Crash reports

A guest BRK (exit 76), an undefined instruction (77), a host access violation while a guest thread runs (78), an
unimplemented SVC (74) or `svcBreak` with the abort flag (75) write a report: the thread id and its core, the last SVC
and where it was called, `x0..x29`, `sp`, `tpidr` and `tpidrro`, the link register and the frame-pointer chain with
module-relative names (`sdk+0x180d18`; 24 frames at most, each checked readable before it is followed), then every guest
thread's state.

One report at a time: a host fault on another thread meanwhile writes one line and waits for the first report, which
ends the process (at most 10 s, in case it hangs). A fault inside the report itself writes its line and ends the
process at once. Before, the second fault could end the process with the first report half written. The behaviour is
that of mkw-recomp's commit e81c92a8 (itself from totk-pc-recomp a091a60); the code is our own.

### Log

One log per run in `build/logs/`, one line per event, flushed per line:
`[seconds since start] T<host thread id> <subsystem>: <text>`. The first lines list the build variant, every option
and where its value came from. Lines from different threads never interleave (one lock, a leaf: nothing is taken under
it).

### Boot report

When the process ends, the exit hook writes: the exit code; every SVC reached with its count, in first-reached order
(`svc report:`); every IPC command reached with service, interface, id, name and count (`ipc report:`,
`services.md`); and with `--fnprof`, every guest function entered in first-entry order with its count, in
`<log>-calls.tsv` (`boot report:`).

### Platform

`runtime/platform/platform.h` is the only header that knows the operating system: threads (with a large reserved stack;
a background priority, below normal, for work such as the pipeline cache's saves), locks (exclusive, and shared/exclusive
for the pipeline cache) and condition variables, the opt-out from Windows' power saving for background windows
(`plat_power_full`, as mkw-recomp and totk-pc-recomp do), the monotonic clock and sleeps, fixed-address memory reservations and commits, a fault
hook, UTF-8 files, the process (its id, cryptographic random bytes, an exit that ends every thread). Windows (`win32/`):
SRW locks, QPC, a high-resolution waitable timer for sleeps, a vectored exception handler. Linux (`linux/`): pthreads,
`CLOCK_MONOTONIC`, `mmap` with `MAP_FIXED_NOREPLACE`, a SIGSEGV handler on an alternate stack. Nothing above `platform/`
includes an OS header.

### Sleeping until a deadline

`plat_sleep_ns(ns)` returns no earlier than `ns` later: on Windows the thread's high-resolution waitable timer, then 1 ms sleeps if it fired early; it wakes 0.05 to 1 ms late (median 0.32 ms in `present-precise-wait`).
The two frame-pacing waits, the present thread's wait for a picture's display slot (`vk-present.md#the-frame`) and
`AcquireTexture`'s wait for a texture (`frame-pipeline.md#pacing`), use `plat_sleep_until(deadline)` instead, on
`plat_now_ns`'s clock. With `precise-wait = 1` (the default) it sleeps on one high-resolution timer per thread, made at
the thread's first wait and kept (Windows: `CreateWaitableTimerExW` with `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`, a
relative due time; Linux: an absolute `clock_nanosleep` on `CLOCK_MONOTONIC`) up to a margin before the deadline (0.5 ms
on Windows, 0.1 ms on Linux), then spins to it (`YieldProcessor`, `pause`): it returns within microseconds of the
deadline (median 0.001 ms in `present-precise-wait`), at the cost of the margin's CPU per wait. The margins are those
of totk-pc-recomp's `PLAT_WAIT_LATE_NS` (`runtime/platform/platform.h:127-129` at 1657c6b4: "high-resolution waitable
timer" 0.5 ms; Linux 60 us) and the old project's `sleep_until` (read; the code is new). `precise-wait = 0` gives
the old waits back (`plat_sleep_ns` for the time left). Measured: `docs/tested/settings.md`.

### Self-tests

`mtf-recomp --selftest` (or the no-game `mtf-recomp-selftest`) runs the runtime's own tests without the game, in a
process with the same kernel and memory: 34 tests in 11 groups (`runtime/tests/README.md` lists them).
`--selftest=NAME` runs one. Their folders beside the program (`selftest-*`) have fixed names, so one program runs its
self-tests once at a time: a second run waits for the first (`selftest.lock`, up to 100 s) before it starts.

## What the console does

Horizon's kernel (Atmosphère's mesosphere is the readable re-implementation this page compares with) runs each
process's threads on the cores its NPDM allows, serves SVCs in the kernel, and passes IPC messages between processes
through the kernel's session objects. System services live in other processes (sm, am, fs, ro...).

## What we do the same and where we differ

| Subject | Same | Different, and why |
|---|---|---|
| SVC numbers, registers, results | yes, Horizon AArch64 ABI and result values | |
| Handles | value format, pseudo handles, table size from the NPDM | |
| Events | two-sided, as Horizon | |
| Shared memory | Unmap's checks | each view is a copy updated by host writes: no host mapping trick is needed for the read-only views the boot maps; a guest-writable shared memory (later phases) needs one backing for all views |
| Tick | 31.25 MHz | counted from the process's first read, not the console's boot (no game behaviour depends on the absolute value in the boot) |
| IPC | message formats, the SVCs' checks | the service runs in the client's process, on the client's host thread; the yield models the console's blocking |
| Unimplemented | | a fatal error naming it, never a silent success (AGENTS.md) |

Measured on the boot to the NRO capture (machine and date in `nro-capture.md`): 23 distinct SVCs, about 240 calls
(the counts of the lock SVCs vary by a few between runs with thread timing), 44 distinct IPC commands. On the boot to
the first graphics call (`../game/boot.md`, 2026-12-07): 27 distinct SVCs (the four new: SetThreadPriority,
WaitForAddress, ResetSignal, SignalToAddress), 848 to 1,133 calls over four runs, 65 distinct IPC commands. On the boot
to the audio service (phase 5a, `../game/boot.md#graphics-and-input`, four runs of 2026-12-07): 28 distinct SVCs (the
new one: SleepThread), 1,185 to 2,782 calls (the lock and address-arbiter SVCs vary with thread timing), 80 distinct
IPC commands.

## Options

`trace-svc` (every SVC with its arguments and result), `trace-ipc`, `fnprof`, `ipc-yield`, `thread-start-wait`,
`thread-start-delay`, `timeout`, `hang`
(`build.md#options`, `build.md#the-watchdog`).

## How to test it

`build/bin/avx2/mtf-recomp-selftest.exe --selftest` (the gate runs it). The kernel's tests:
`ticks`, `sleep` (test_base.c); `handles-events`, `events-cancel-debug` (test_sync.c: ClearEvent on both sides,
CancelSynchronization's order, OutputDebugString, Break with the notification flag, SynchronizePreemptionState);
`ipc`, `ipc-time`, `ipc-pctl` (test_ipc.c); `memory-shared` (test_memory.c).

## Known problems

- 16 SVCs of the game's code have no handler yet (listed above); none is reached on the boot to the NRO capture.
- A guest-writable shared memory mapped twice would not see its own writes in the other view (none exists yet).
- The tick's origin is the process start, not the console's boot.

## Code files

`runtime/core/kernel/`: `svc.c` (the table, GetInfo, Break, OutputDebugString), `kern_object.c` (handles, events,
shared memory), `kern_ipc.c`, `kern_time.c`, `kern_crash.c`, `kern_thread.c`, `kern_sync.c` (`threads.md`),
`kernel.h`, `kern_int.h`; `runtime/core/base/` (`log.c`, `cfg.c`, `result.h`); `runtime/platform/`;
`runtime/tests/selftest.c`.
