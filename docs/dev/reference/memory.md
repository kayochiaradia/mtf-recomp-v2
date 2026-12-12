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

Each region is one host reservation made at start (`memory:` lines at the top of the log). The pool (memory the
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

## How to test it

`build/bin/avx2/mtf-recomp-selftest.exe --selftest=NAME` (the gate runs them), `runtime/tests/
test_memory.c`:

| Test | Checks |
|---|---|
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

## Code files

`runtime/core/memory/mem.c`, `mem.h`; `runtime/platform/win32/plat_win32_mem.c`,
`runtime/platform/linux/plat_linux_mem.c`; `runtime/tests/test_memory.c`.
