# What phase 3 took from mkw-recomp's runtime

Read 2026-12-06 for phase 3 (platform, memory, kernel, loader, threads). Facts about the sources and what was done
with them; the rules that resulted are in `../dev/reference/` (`kernel.md`, `memory.md`, `threads.md`, `loader.md`,
`build.md`) and the choices in `../decisions/`.

## Sources

| Project | Where | Commit | Licence | Use |
|---|---|---|---|---|
| mkw-recomp (Mario Kart World on PC) | https://github.com/adriadam10/mkw-recomp, local copy read-only | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT, Copyright (c) 2026 Adrià | code adapted (below) |
| totk-pc-recomp, MacNativeGames, LAS Recomp: where mkw-recomp's kernel, memory and loader come from | via mkw-recomp | as `THIRD_PARTY_NOTICES.md` | MIT | through mkw-recomp only |
| Atmosphère (mesosphere, sm, ro, lm) | https://github.com/Atmosphere-NX/Atmosphere | read 2026-12-06 | GPL-2.0 | behaviour only: the order of checks and results of the SVCs, sm's access check, ro's checks, lm's packet layout. No code |
| switchbrew | https://switchbrew.org | read 2026-12-06 | wiki | command ids, message layouts, NRR, applet message numbers. No code |
| libnx `hipc.h`, `cmif.h`, `tipc.h` | https://github.com/switchbrew/libnx | read 2026-12-06 | ISC | message layouts. No code |
| nxnative | local notes | read 2026-12-06 | (facts only, by the project's rule) | facts: the rtld lookup slot (`rtld+0x888`), the NRR version-1 layout, the thread limit (FreeThreadCount), SignalToAddress's `value - 2` |
| Ryujinx `AppletStateMgr` | https://github.com/Ryujinx/Ryujinx | read 2026-12-06 | MIT | documented behaviour only: the messages an application finds at launch. No code |
| LZ4 block format | `lz4_Block_format.md` | | BSD-2 (the document) | the NSO segment decoder is written from the specification |

## What was taken, and how

| Our file | From mkw-recomp | How |
|---|---|---|
| `runtime/platform/platform.h` | `runtime/platform/platform.h` | adapted: the same split (one header, one implementation per OS) and contracts (fixed reservations committed later, decommitted pages read zero, a monotonic ns clock, condition variables with timeouts) |
| `runtime/platform/win32/*.c`, `linux/*.c` | `win32.c`, `win32_mem.c`, `win32_fs.c`, `linux.c`, `linux_mem.c`, `linux_fs.c` | written after them: the same choices, our code |
| `runtime/platform/plat_jmp.h` | `win32_jmp.c` (its own assembly) | replaced: the compiler's `__builtin_setjmp`/`__builtin_longjmp`, no unwinder, the same on both hosts |
| `runtime/cpu/dispatch.c`, `hostfn.c`, `sjlj.c` | the same names | adapted (below) |
| `runtime/core/kernel/svc.c` | `svc.c`, `kernel_svc.c` | adapted: a table instead of a switch |
| `runtime/core/kernel/kern_object.c`, `kern_thread.c`, `kern_sync.c` | `kernel.c`, `kernel_cores.c`, `kernel_svc.c` | adapted: split by subject |
| `runtime/core/memory/mem.c` | `runtime/core/memory/memory.c` | adapted |
| `runtime/core/loader/nso.c`, `link.c`; `runtime/core/boot/boot.c` | `runtime/core/boot/loader.c`, `boot.c` | adapted: the loader split into reading (nso.c) and linking (link.c) |
| `tools/build/build.py` | `tools/build/build.py` | its v2/v3 variants and the software `fma` (the v2 variant and the `fma` removed by decision 0016: one level, x86-64-v3); the rest ours |
| `runtime/core/kernel/kern_ipc.c`, `runtime/sdk/ipc/ipc.c`, `runtime/sdk/services/*.c`, `runtime/sdk/fs/romfs.c`, `kern_crash.c`, `kern_time.c`, `npdm.c`, `runtime/core/base/*`, `runtime/app/*`, `runtime/tests/*` | | ours (mkw-recomp has no IPC: it replaces the SDK's service calls by name) |

## Where its shape was kept

- One host thread per guest thread with a large reserved host stack; a kernel lock and a condition variable per
  thread; six virtual cores a thread holds only while running guest code; a better waiter asks a holder to give its
  core up at its next checkpoint (an SVC or an indirect call).
- One reservation per memory region; the heap grows in place; thread stacks moved into the stack region by copy;
  physical memory in the alias region counted against a pool of 9809 MiB (its figure, from eden-nx2's memory
  arrangement); QueryMemory built from the books; the Switch 2 GetInfo ids 29-33; unmapped host space answered as
  taken (Code, RX) so the SDK never maps over it.
- Flat dispatch tables of 32-bit offsets, one slot per guest instruction, `musttail` jumps, the preemption check on
  every indirect call; host functions at synthetic guest addresses; guest `setjmp` owners.
- The boot: the main thread calls `nn::init::Start(handle, 0, three callbacks for rtld's work)`; module initializers in
  load order; the resolve order (override by name, the first module that defines it, weak names to 0).

## What changed, and why

| Change | Why |
|---|---|
| Fixed region addresses (decision 0001) instead of a search and a re-exec | logs and crash reports comparable between runs; one less start-up path. Needed `--disable-high-entropy-va` on Windows (measured: the alias region collided with a host heap) |
| Region sizes as Horizon sizes a 39-bit space (alias 64 GiB, heap 8 GiB, stack 2 GiB) | fidelity: the SDK reads them with GetInfo and sizes its allocators from them |
| Lazy commit by a fault hook on both hosts | the alias region is 64 GiB; committing it is impossible, committing per map call is slow |
| A moved stack's source reported Locked (attribute 1) | mkw-recomp reported 4 (DeviceShared); Horizon locks the source (mesosphere `KPageTable::MapMemory`) |
| MapMemory from CodeData | measured: the SDK moves a thread stack out of `main`'s `.bss`; Horizon allows it (`KMemoryState_FlagCanAlias`) |
| Handle values in Horizon's format (`linear id << 15 | slot`), a table as large as the NPDM says, reference-counted objects, the readable side of an event as its own object | fidelity; closing a handle another thread waits on is safe |
| Priorities, cores and the handle table from the NPDM instead of constants | one source of truth; the same code for another game |
| SignalToAddress type 2 with count <= 0 stores `value - 2` | mesosphere does; mkw-recomp stored `value - 1` (nxnative's notes record the same difference) |
| Condition variable waiters handed to the mutex owner keep their timeout; every wait list wakes by priority then arrival; the key's word written before the mutex is released and cleared when no waiter is left | mesosphere's `KConditionVariable` |
| WaitSynchronization: signalled, then a zero timeout, then the cancel | mesosphere's `KSynchronizationObject::Wait`; found by a self-test |
| IPC served (sm, sessions, domains, one file per service) instead of a fatal error in the IPC SVCs | decision 0004: the SDK's client code runs lifted |
| An unresolved strong import gets a trap of its own that names it (mkw-recomp: one shared trap) | the crash names the symbol and the caller |
| One dispatch table per range of adjacent modules | the module window and the host-function window are 4 GiB apart |
| `__builtin_setjmp` instead of its assembly | ucrtbase's `longjmp` unwinds and fast-fails over frames without SEH data; the builtins do not unwind and need no assembly per host |
| No "original" chaining or per-call profiling in host functions; no fibers, preemption timers or scheduling diagnostics | not needed by the boot; a later phase adds them with a measurement |
| The CPU variant as a build option with its own folders, chosen from CPUID, and a start-up check that refuses with a message | the owner's requirement then; mkw-recomp builds both for a release. Since decision 0016 one level, x86-64-v3, and the check says no build runs on an older processor |

## Not taken

- mkw-recomp's replacement of SDK functions by name (`runtime/sdk/*` overrides) and its NVN, audio and input layers:
  decision 0003 and 0004 for the first; later phases for the others.
- Its `.nup` reader in C (`runtime/sdk/fs/nup.c`): the RomFS is served from a map prepared in Python
  (`tools/prepare/romfs.py`), and the archive `42` waits for phase 5's block index.
