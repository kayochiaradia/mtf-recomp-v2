# Memory

## What it is

The guest's address space inside the host process, and the memory SVCs that change it: SetHeapSize,
SetMemoryPermission, SetMemoryAttribute, MapMemory/UnmapMemory, QueryMemory, MapPhysicalMemory/UnmapPhysicalMemory,
MapSharedMemory/UnmapSharedMemory, and GetInfo's memory ids. `runtime/core/memory/mem.c` keeps the books; the host
memory underneath is `runtime/platform/*/plat_*_mem.c`. A guest address is the host address (decision 0001): lifted
code loads and stores through plain pointers.

## How it works

### Regions

Horizon gives a 39-bit application `[0x8000000, 2^39)` with an alias region of 64 GiB, a heap region of 8 GiB and a
stack region of 2 GiB (mesosphere's `KAddressSpaceInfo`). The sizes are Horizon's; the places are ours, fixed:

| Region | Base | Size | Holds |
|---|---|---|---|
| alias | `0x1000000000` | 64 GiB | physical memory the SDK maps (MapPhysicalMemory) |
| heap | `0x2000000000` | 8 GiB | the heap (SetHeapSize) |
| stack | `0x2200000000` | 2 GiB | thread stacks moved here (MapMemory) and the main thread's stack |
| kernel | `0x2280000000` | 1 GiB | thread local regions and other guest-visible kernel pages |
| map | `0x3000000000` | 64 GiB | free space where the SDK maps shared memory |
| modules | `0x7000000000` | 94 MiB | `main`, `sdk`, the NRO slot (`layout.md`) |
| hostfn | `0x7100000000` | 1 MiB | host functions' guest addresses; never mapped |

By default each region is one host reservation made at start (`memory:` lines at the top of the log). The pool (memory the
application may commit) is 9809 MiB, mkw-recomp's figure for a 12 GB Switch 2 (from eden-nx2's memory arrangement,
not measured on a console); the system resource is 32 MiB, the size the game's NPDM asks for.

### Host memory

A reservation takes address space only. On Windows: `VirtualAlloc(MEM_RESERVE)` at the fixed address, commits and
decommits inside it. On Linux: a `PROT_NONE`, `MAP_NORESERVE` mapping placed with `MAP_FIXED_NOREPLACE`; a commit is an
`mprotect` (the kernel allocates on first touch); a decommit maps fresh pages. Decommitted pages read as zero when
committed again, as fresh pages do on the console. Heap and alias pages are committed lazily: the first access to an
uncommitted page faults, the fault hook (on the faulting thread) commits the 2 MiB granule around it if the books say
the page is mapped, and the access runs again. An access to a page the books do not map stays a fault (a crash
report, exit 78).

### Waiting for memory

Windows refuses memory past the commit limit (RAM plus page file) while it makes a page file it manages larger, and on
some drivers video memory counts towards the same limit. For a moment every request of the process can fail, and the
same one succeeds a little later. A refused commit therefore waits (`core/base/mem_wait.c`): it is tried again every
10 ms for at most `--mem-wait` seconds (default 30), then fails exactly as before (the message and exit code 70, or the
crash report of a first use). Only a refusal for want of memory waits (`plat_mem_short`: `ERROR_COMMITMENT_LIMIT`,
`ERROR_NOT_ENOUGH_MEMORY`, `ERROR_NO_SYSTEM_RESOURCES`; `ENOMEM` on Linux); any other fails at once. Each wait writes one
log line when it is over: what was asked for, how long it took, whether it was given, and the PC's commit figures.

It covers every commit of `mem.c`, first uses included (the wait is then in the fault handler of the thread that touched
the page, and the books are read again at each try), a texture's memory and an upload arena's host memory (`vk_mem.c`,
which also gives its spare upload chunks back at each try). The caller keeps its locks: during a wait under the books'
lock the other memory SVCs wait too. The dispatch tables' commit (`cpu/dispatch.c`) and `malloc` do not wait. The method
is totk-pc-recomp's `oom.c`. Not seen on a real shortage yet: the self-tests refuse requests on purpose.

### A stack that cannot grow

Windows commits a thread's stack page by page as it is used (a guest thread reserves 256 MiB). Out of commit, it raises a
stack overflow with the stack nearly unused, and no request of ours was refused, so the wait above never sees it. The
fault handler asks `plat_win32_stack_grow` first: when the reservation still has room and the refusal is for want of
memory, it waits for up to five seconds and lets the thread go on, with one log line. A stack really used up goes to the
crash report at once. Each thread keeps 32 KiB for the exception itself (`SetThreadStackGuarantee`), without which some
PCs end the process with no report. From mkw-recomp (MIT, a6734383, 5b210b4e). `tests/test_win32_stack.py` runs it
against Windows under a job's memory limit.

### Bounded reservations

On Windows, `--vk-pool-run-break 1` (the default since 2026-12-22) reserves each fixed guest region at start as adjacent private reservations of
16 MiB (`MEM_RUN_BREAK_PIECE`, `mem.h`) at the region's own addresses, made in pairs, before any guest page is
committed; a tail shorter than a piece is one reservation. Windows ends the run `VirtualQuery` reports at an
allocation boundary even when the pages on both sides are committed read-write, so a query of a committed guest
address walks at most the rest of its piece instead of the rest of a run of committed alias chunks, which is GiB long
on the court load (`vk-memory.md#lazy-import`: a host-memory import pays that walk twice). The guest sees none of it:
QueryMemory answers from the books, so a mapping over any number of boundaries is one mapping, and every byte stays
at its address. [Microsoft Learn, VirtualQuery](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery)
and [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information).

**The piece's size.** Measured 2026-12-12 on the i9-11900K, Windows 11 (build 26200), branch `run-break` on
`a1bd412`, standalone programs built on `plat_win32_mem.c`, no game: the whole guest space (139 GiB: alias, heap,
stack, kernel, map, host functions, modules) reserved with `MEM_WRITE_WATCH`. The walk is the median of 16 queries
at the first page of a piece inside a 2 GiB run committed 2 MiB at a time, every page written. Exit is from
`CreateProcess` to the process's end after `TerminateProcess`, median of 5 rotated passes (minimum-maximum), with no
page committed in the regions, then with commits like the game's (6 GiB of alias, 1 GiB of heap, 64 MiB of stacks,
2 MiB of kernel, 32 MiB of map, the modules):

| Piece | Reservations | Set-up | `VirtualQuery` walk | Exit, nothing committed | Exit, the game's commits |
|---|---:|---:|---:|---:|---:|
| one per region (`--vk-pool-run-break 0`) | 7 | 0.3 ms | 12,770 µs (the 2 GiB run) | 9 ms (7-92) | 62 ms (47-150) |
| 2 MiB | about 71,200 | 49 ms | 19 µs | 32.2 s (23.9-36.1 s) | 295 ms (267-675) |
| 16 MiB | about 8,900 | 8 ms | 151 µs | 400 ms (332-582) | 72 ms (69-210) |
| 32 MiB | about 4,450 | 5 ms | 291 µs | 107 ms (98-207) | 66 ms (56-174) |

Process exit grows with the square of the reservation count (an earlier run of the same program, nothing
committed: 19.0 s, 1.24 s, 328 ms, 89 ms and 34 ms for 2, 8, 16, 32 and 64 MiB pieces; a quarter, half and all of
the space in 2 MiB pieces: 2.2, 6.7 and 19 s), almost all of it kernel time. It is cheaper when the regions have
committed pages, and the runtime always leaves by `TerminateProcess` (`plat_exit`), and releasing the pieces before
leaving costs about as much (2 MiB pieces: 175 ms to release them, 238 ms with the exit). With 2 MiB pieces, as first
written, every run paid about 0.3 s at exit, and a run ending before a region was used (a boot failing early, a
launcher closing it then) half a minute of kernel time, its window and memory held meanwhile. 16 MiB keeps each walk
at a hundredth of the court load's (0.15 ms against 14-22 ms an import) for 8 ms at start and, at exit, 10 ms more
than one reservation per region with the game's commits, or 0.4 s for a run that never used a region. Committed
pages and contents are the same at any size; only these costs change.

**Range calls.** A commit (`VirtualAlloc`), decommit (`VirtualFree`), protection change (`VirtualProtect`) or
write-tracking query (`GetWriteWatch`) over a range crossing two reservations fails and changes nothing (measured:
error 487 for the commit and the protection, 87 for the decommit and the query; the side before the boundary keeps
its state, protection and written pages). `plat_win32_mem.c` therefore cuts each call at the reservations'
boundaries. Before a protection change over a boundary it checks that every page is committed, because
`VirtualProtect` over one reservation refuses an uncommitted page without changing any: a refusal past a boundary
leaves the pages before it as they were. A write-tracking query appends each piece's pages in address order into the
caller's one array, each call given what is left of it (a count of 0 makes `GetWriteWatch` fail); with reset, a write
racing a piece's reset is reported or kept for the next query, as within one reservation. A commit or decommit
refused part-way leaves the earlier pieces done; the runtime then stops (`must`, exit 70), as it does for any refused
commit. Lazy commit (a 2 MiB granule never crosses a piece), zero-on-remap, stack moves, code memory, shared and
transfer memory all go through these calls. [Microsoft Learn, VirtualAlloc](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc),
[VirtualFree](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree),
[VirtualProtect](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect) and
[GetWriteWatch](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-getwritewatch).

**One buffer over a boundary in a system call.** Measured with one buffer half on each side of a boundary between
two committed reservations: `ReadFile` of 1 MiB (buffered and `FILE_FLAG_NO_BUFFERING`, overlapped), `WriteFile` of
1 MiB (both ways), a 256 KiB TCP `send` and `recv` and a 32 KiB UDP `sendto` and `recvfrom` on loopback all succeed
with the same bytes (`VirtualLock` too, which the runtime does not use). `memory-blocks-twin` repeats the file case
through `plat_file_write` and `plat_file_pread`. A Vulkan host-memory import spanning two reservations, and a GPU
write through it on both sides, work on NVIDIA 621.47 (`gfx-vk-import`); other drivers are not tested, and one that
refused would log "could not be imported: draws reading it read zeros" for each pool over a boundary.

**Start and its race.** The pieces are made one after another (8 ms for the whole space), not claimed in one call.
Something else in the process allocating inside a region meanwhile would have to choose that address: allocations
without one go bottom-up from low addresses (the program is linked without high-entropy ASLR, `build.md`) or
top-down from the top of the 128 TiB space, and the regions start at 64 GiB. If it happens anyway, the region's pieces
are given back and the region is claimed as one reservation, as without the option (its pairs counted as fallbacks);
while the address stays taken, start fails with the same error as without the option. Claiming each region at once
was measured and not taken: one placeholder reservation (`VirtualAlloc2`, `MEM_RESERVE_PLACEHOLDER`) split and each
piece replaced with `MEM_REPLACE_PLACEHOLDER | MEM_WRITE_WATCH` works, write tracking included, but cost 180 ms for
2 MiB pieces against 48 ms, for a race no run is known to lose.
[Microsoft Learn, VirtualAlloc2](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc2).

**Fallbacks.** A pair whose second half is refused is reserved whole at the same address (a 32 MiB reservation, still
tracked). Without memory for the region's bookkeeping, the region is one reservation. The end of the log gives
`memory: host reservation pairs split N, fallbacks M (pairs kept whole)`; with the option on and nothing refused,
M is 0 and N is 4,448 in the self-tests' layout.

Linux keeps one mapping per region with either value (`plat_linux_mem.c`: the function takes the plain path). Its
entries in `/proc/self/maps` are VMAs; what a Vulkan driver's host-pointer query costs there is not measured, so no
benefit is assumed. [Linux kernel documentation, The /proc Filesystem](https://www.kernel.org/doc/html/latest/filesystems/proc.html).

### Write tracking

(Phase 5c.) The Vulkan back end keeps device copies of the game's memory pools (`vk-memory.md#mirrors`) and needs to
know which pages the CPU wrote since it last looked. `plat_mem_written(addr, n, pages, reset)` gives the 4 KiB pages
of a range written since the last reset (and resets them). On Windows every reservation and `plat_mem_alloc` block is
made with `MEM_WRITE_WATCH` and the call is `GetWriteWatch`: the kernel marks pages as they are written, at no cost to
the writes. Linux returns -1 (not tracked yet: soft-dirty bits or userfaultfd would do it); the back end then reads
pools in place and has no copy mode. `plat_mem_reserve_any` (address space anywhere, no tracking, committed page by
page with `plat_mem_commit`) is for what nothing asks about: the dispatch table (`loader.md#dispatch`).

### Heap

`svcSetHeapSize(size)`: a multiple of 2 MiB (InvalidSize), at most the heap region (OutOfMemory), within the pool
(LimitReached). Growing commits nothing until touched; shrinking decommits the tail, refused while a moved stack's
source lies in it (InvalidCurrentMemory). The heap always starts at the region's base.

### Physical memory

`svcMapPhysicalMemory(addr, size)` in the alias region: only the pages of the range that are still unmapped are
mapped and counted against the pool; pages already mapped keep their contents. `svcUnmapPhysicalMemory` returns pages
to the pool (decommitted: they read zero when mapped again). The SDK's `StandardAllocator` grows into the alias region
this way (21 calls on the boot to the NRO capture).

The default run log records the first SVC and the end-of-run call count. Use `--trace-svc 1` to see each successful
physical map or unmap with the alias MiB mapped at that call. Pool-limit and overlapping-stack-map failures keep
their detail in either mode. On the Free Play court load (2026-12-11, i9-11900K, Windows 11, RTX 5080, driver 621.47,
`cd08c61`), the previous default flushed 10,243 successful map lines between 77.0 and 80.08 s in final-4. This is a
count of log writes. The effect on loading time still needs a paired run.

The commits these maps cause, measured 2026-12-12 on the same machine and route (branch `sched-convoy`, a temporary
counter, now removed), in six runs: 12,700 to 13,050 commits a run, every one in the alias region and none in the
heap; 11,100 to 11,450 of them from a fault, and 3 to 5 with the kernel lock held (0.1 ms in all). About 770 to 810
fall in the first 1.5 s of the Controls screen (1.06 to 2.74 s summed, single commits up to 37 ms) and 10,000 to
10,950 in the white screen before the court (0.35 to 7.1 s summed, run to run); the players' entrance has 1 to 5.
They do not cause the entrance's long frames ([Threads](threads.md#the-entrance-convoy-against-the-earlier-port)).
The earlier port committed the heap at SetHeapSize and an alias range when it was mapped. Committing at the map here
(a temporary switch, one run): the same number of commits, now under the books' lock, so a white screen of 9.0 s
with 2.5 s (Controls) and 5.3 s (white) of kernel-lock waits, the entrance unchanged (4 frames over 100 ms, worst
137 ms), private commit peak 8,076 MiB against 8,032 to 8,272 MiB lazily. Not kept.

### Stack moves

`svcMapMemory(dst, src, size)` moves a thread stack into the stack region from the heap, the alias region, or a
module's data (a static stack in `.bss`: CodeData pages can be aliased on Horizon, mesosphere's
`KMemoryState_FlagCanAlias`; the SDK does this for one of the boot's threads). The host cannot alias one page at two
addresses cheaply, so the pages are copied to `dst`, and the source is inaccessible while moved, as on Horizon (its
QueryMemory state stays Normal or CodeData, with the Locked attribute and no permission), so nothing can see two
copies. `svcUnmapMemory(dst, src, size)` copies back and gives the source its access again; arguments that do not
match a move are InvalidCurrentMemory.

### Code memory

`ro`'s MapProcessCodeMemory, as `ldr:ro` uses it for the game's NRO (`nro-module.md#mapping`): `mem_map_code(dst,
src, n)` moves the pages of `[src, src+n)` into a module slot the layout reserved, by copy, as a stack move does. The
source must be Normal memory (the heap, or mapped alias pages; mesosphere's `KMemoryState_FlagCanCodeAlias`), the
destination free pages inside the modules' span that no loaded module covers; otherwise InvalidCurrentMemory or
InvalidMemoryRegion. The source stays Normal, Locked, with no permission, while the code is there. The loader then seals
the slot as a module with `alias = 1`: its pages are AliasCode (text, rodata) and AliasCodeData (data, `.bss`), and are
not counted against the pool a second time (they are the game's own heap or alias pages). Measured on the boot: two
moves, the NRO (`0x179e000` bytes from the alias region) and its `.bss` buffer (`0x2d60000` bytes); 0.093 s pass from
`ldr:ro`'s request to the mapped module, the NRO's SHA-256 and its dynamic section included.

### Module pages

The loader commits each module and seals it: text and rodata read-only to the host (guest code never runs natively),
data read-write. `svcSetMemoryPermission` on a module's data pages accepts None, R or RW (RELRO after relocation is the
use: 2 calls on the boot), refuses pages with the PermissionLocked attribute or a moved stack's source
(InvalidCurrentMemory). `svcSetMemoryAttribute` accepts only the permission lock, as Horizon does for these pages (4
calls). SetMemoryPermission on heap or alias pages is a fatal error naming the call (Normal memory can be reprotected
on the console; it needs a per-page permission map not built yet).

### Kernel pages

Thread local regions (0x200 bytes each, `TPIDRRO_EL0`) and other guest-visible pages the kernel owns (the rtld lookup
slot, `loader.md#the-rtld-lookup-slot`) come from the kernel region, with a bump allocator and a free list per size:
threads come and go and their regions are reused. QueryMemory reports them as ThreadLocal.

### Shared memory

`svcMapSharedMemory(handle, addr, size, perm)` maps a view of a shared memory object at an address in the map region
the SDK chose (it asks QueryMemory for free space); each view is a copy of the object's bytes that host writes update
(`kernel.md#shared-memory`). A guest write is seen by that view only. Overlap with any mapping is InvalidCurrentMemory.

### Transfer memory

The pages of a transfer memory object (`kernel.md#transfer-memory`): `mem_transfer_lock` keeps the owner's range with
the permission it kept (None: the host protects the pages, so an owner access faults as on the console);
`mem_transfer_map` maps the borrower's view, state Transfered, read-write, in the stack or map region, as a copy of
the owner's bytes; `mem_transfer_unmap` copies the view back to the owner's pages and frees it. A copy is exact here
because the owner cannot touch its pages while they are lent (permission None, the only one implemented). Unlocking
while a view is mapped waits for the unmapping.

### QueryMemory

`svcQueryMemory(info, addr)` answers from the books, in Horizon's 0x28-byte MemoryInfo: base, size, state (Free 0,
Code 3, CodeData 4, Normal 5, Stack 0xB, ThreadLocal 0xC, Inaccessible 0x10, ...), attribute (Locked 1,
PermissionLocked 0x10), permission. A module's text is Code RX, rodata Code R, data CodeData RW (or what
SetMemoryPermission set). Inside the address space, what no region of ours covers belongs to the host and is answered
as taken (Code, RX), as mkw-recomp does, so the SDK never picks it for a mapping of its own; below `0x8000000` and
from `2^39` on is Inaccessible.

### The fast check

Host code handed guest memory asks `mem_guest_ok(addr, size, write)` first: the IPC buffers, and above all the words
of `svcWaitForAddress` and `svcSignalToAddress` (the game's light events: tens of thousands of calls a second in a
match). The answer is the books' (QueryMemory's) and the pages are committed before the host touches them. With
`--mem-check fast` (the default since 2026-12-11) the common cases are answered without the books' lock and without a
system call:

- the heap up to its size, and the alias region's mapped pages (one byte a page, as before), are Normal and
  read-write unless lent: a bit a 4 KiB page marks the source of a moved stack, of code memory or of transfer memory,
  set before the pages lose their permission and cleared once no source covers the page;
- a 2 MiB chunk whose mapped pages are all committed has a bit of its own, set by the commit and cleared, after a
  generation count is raised, before pages of the chunk are decommitted or mapped again (a heap that shrinks or grows,
  `svcUnmapPhysicalMemory`, `svcMapPhysicalMemory`). A check of a chunk without the bit commits it as before, so a
  check that saw a chunk committed never answers for pages unmapped since;
- a module's pages answer from its permission table, unless a range of its data is lent (a short list read under a
  sequence count);
- everything else (a lent page, an unmapped page, past the heap, the stack and map regions, shared and transfer
  views) asks the books under their lock, as `--mem-check books` does for every check.

Measured before the change (2026-12-11, i9-11900K, Academy clay court, 127 s profile of 6328e01): `mem_guest_ok` held
10,333 of the process's 63,461 busy samples (16 %): 7,511 in `mem_query` (4,806 acquiring its lock) and 2,794 in
`VirtualAlloc(MEM_COMMIT)` of chunks already committed, nearly all from the light events of the main thread and the
six workers. After it (the same court, 3 runs each way alternated against 6328e01): the process's CPU over the 127 s
run 120.2 s instead of 167.9 (medians), the main thread's kernel time 12.8 s instead of 20.8, the six workers' 8.6 s
instead of 17.7, 60 fps both ways. The replay thread's mirror refresh got cheaper too (0.49 ms a job instead of 0.82,
the same scans): its `GetWriteWatch` calls had waited on the same address space as those system calls.

### GetInfo

The memory ids of `svcGetInfo`: alias region 2/3, heap region 4/5, total memory 6 and 21 (the pool), used memory 7
and 22 (heap + mapped physical pages + the system resource in use), ASLR region 12/13 (the whole 39-bit space), stack
region 14/15, system resource 16 (32 MiB) / 17 (0x10000, the kernel's page tables, not modelled), alias extra size 28
(0), and the Switch 2 ids 29 (end of the alias region), 30-32 (0) and 33 (the page size). Every answer is logged.

### The memory account

Each region is a row of the memory account (`memory-budget.md#host-ram`): the heap, the alias region, the stack
region, the kernel pages, the map region and the modules register their reservations at `mem_init`, and the report
measures the committed and the resident bytes inside each. The alias region's page map is a row of its own.

## What the console does

Horizon's page tables map each region; the heap and physical memory come from the application's pool; MapMemory
aliases the same physical pages at the stack address and locks the source; shared memory is one set of physical pages
in every process that maps it.

## What we do the same and where we differ

| Subject | Same | Different, and why |
|---|---|---|
| Region sizes, states, attributes, results | yes | |
| Region places | | fixed by us (decision 0001); Horizon randomizes them |
| Stack moves | source locked and inaccessible while moved | the pages are copied, not aliased (no cheap aliasing on the host); invisible to the guest |
| Code memory (the NRO) | source locked and inaccessible; AliasCode / AliasCodeData states | copied into the layout's fixed slot (decision 0002), not aliased at a random address; never unmapped (1.1.1 does not unload its NRO) |
| Shared memory | | one copy per view, host writes update all; guest writes are not shared between views |
| Pool | | 9809 MiB, not measured on a console |
| SetMemoryPermission | module data pages | heap and alias pages: fatal error (not reached) |

Measured on the boot to the NRO capture: 21 MapPhysicalMemory, 7 MapMemory and 6 UnmapMemory, 1 MapSharedMemory,
2 SetMemoryPermission, 4 SetMemoryAttribute; the counts of QueryMemory and GetInfo vary a little with thread timing.

## Options

`--mem-check fast|books` (`MTF_MEM_CHECK`, default fast): how host code checks the guest memory it is handed
(`#the-fast-check`); books asks the books under their lock every time, as before 2026-12-11. `trace-svc` logs every
memory SVC (`build.md#options`).

`--mem-wait SECONDS` (`MTF_MEM_WAIT`, 0 to 120, default 30): how long refused memory is asked for again
(`#waiting-for-memory`); 0 ends the run at once, as before 2026-12-23.

`--vk-pool-run-break 0|1` (`MTF_VK_POOL_RUN_BREAK`, default 1, Advanced → GPU memory, read at start): the guest
regions as 16 MiB host reservations on Windows (`#bounded-reservations`); no effect on Linux.
[GPU import measurements](vk-memory.md#bounded-host-imports).

## How to test it

`build/bin/avx2/mtf-recomp-selftest.exe --selftest=NAME` (the gate runs them), `runtime/tests/
test_memory.c`:

| Test | Checks |
|---|---|
| `memory-pool-blocks` (Windows; run it with `--vk-pool-run-break 0` and `1`, the gate runs the default, 1) | Three pieces of alias pages mapped 2 MiB at a time: one guest mapping; one committed host run per piece (1) or one run (0); the exact written pages on both sides of both boundaries before and after a reset, and over one boundary; a stack move over two boundaries; a protection refused past a boundary leaves the page before it writable; unmapped pages read zero when mapped again |
| `memory-blocks-twin` (Windows, whatever the option says) | A region divided by `plat_mem_reserve_blocks` and one reservation of the same size given the same calls: runs end at every boundary on the divided one only; commits, exact written pages (whole, over two boundaries with reset, what the reset left), protections (one refused at an uncommitted page past a boundary, the page before it still writable), zero after a decommit, a file written from and read into one buffer over a boundary, the committed bytes: the same answers on both |
| `memory-block-fallback` (Windows) | A refused half (32 KiB halves: a reservation starts at a multiple of 64 KiB): the pair reserved whole, still tracked; an address taken in a later pair: the region refused, its owner keeps it, the earlier pieces given back |
| `memory-wait` | `mem_wait`: done at once, done at the fourth try, refused for another reason (no further try), refused to the end of a 1 s bound, no wait with 0; on Windows a commit at an address nobody reserved is not a shortage |
| `memory-physical` | MapPhysicalMemory in the alias region (2 MiB at alias + 0x10000000), contents kept, GetInfo 7 used memory, unmap, zero on remap |
| `memory-heap-query` | QueryMemory: the heap Normal RW where GetInfo puts it, Free past its end, a module's code Code RX, the end of the space Inaccessible |
| `memory-permission` | SetMemoryPermission and SetMemoryAttribute on module data, the lock, the errors |
| `memory-map-stack` | MapMemory from the heap into the stack region, the source locked, UnmapMemory |
| `memory-map-from-data` | MapMemory from a module's data (`+0x8000` to stack + 0x200000), the source locked while moved (its permission cannot change); read-only data and code are no source |
| `memory-shared` | a 0x2000-byte read-only shared memory, two views, host writes seen in both, UnmapSharedMemory's InvalidSize and InvalidCurrentMemory |
| `memory-fast-check` | `mem_guest_ok` with `--mem-check books` and then `fast`, the same answers: the heap and past its end, a chunk the heap grows by and gives back, alias pages mapped, one unmapped after a check (refused), mapped again (zeroed), a moved stack's source and its neighbour page, transfer memory, a module's text, data and data lent as a stack |
| `ro-map-code` (`test_ro.c`) | `mem_map_code` from the heap into a free slot: an unaligned address and size refused, a destination where a module is refused, the bytes moved, the source Locked with no permission, the same source again refused |

## Known problems

- SetMemoryPermission on heap or alias pages is not implemented (fatal, never silent).
- Code memory is never unmapped: `ldr:ro`'s UnmapManualLoadModuleMemory is not implemented (not reached; fatal).
- Guest-writable shared memory with two views would not share guest writes.
- The pool size is not measured on a console.
- `--vk-pool-run-break 1` (Windows): process exit costs more with more reservations (with 16 MiB pieces 10 ms more
  after the game's commits, 0.4 s for a run that never used a region, `#bounded-reservations`); a host-memory import
  over a boundary is tested on NVIDIA 621.47 only; the gain in the game is measured on that driver only
  (`vk-memory.md#bounded-host-imports`).

## Code files

`runtime/core/memory/mem.c`, `mem.h`; `runtime/core/base/mem_wait.c`, `mem_wait.h`; `runtime/platform/win32/plat_win32_mem.c`,
`runtime/platform/linux/plat_linux_mem.c`; `runtime/tests/test_memory.c`.
