# 0001. Guest address equals host address, at fixed places

Status: accepted (phase 3, 2026-12-06).

## Question

Where does the guest's memory live in the host process, and how does lifted code turn a guest address into a host
pointer?

## Options weighed

1. **Guest address = host address.** Every guest region is reserved in the host process at the address the guest
   sees. A guest pointer is a host pointer; a load is one host load. This is what mkw-recomp, totk-pc-recomp and
   nxnative do.
2. **A base offset.** Guest memory sits in one host block; every access adds the block's base (a register or a
   global). Simpler to place, but every load and store of the 2 million lifted instructions pays an add, and a guest
   pointer handed to host code (IPC buffers, the NRO image, shared memory) needs translating at each boundary.
3. **A software page table.** The emulator approach: fast-path checks on every access. Ruled out by the plan
   ("no emulation").

## Choice

Option 1, with every region at a **fixed** address below 2^39 (Horizon's 39-bit address space):

| Region | Range | Size | Why there |
|---|---|---|---|
| alias | `0x1000000000` | 64 GiB | Horizon's alias region size; the SDK's `StandardAllocator` grows into it with `MapPhysicalMemory` |
| heap | `0x2000000000` | 8 GiB | Horizon's heap region size |
| stack | `0x2200000000` | 2 GiB | Horizon's stack region size; thread stacks are moved here with `MapMemory` |
| kernel | `0x2280000000` | 1 GiB | thread local regions (TLS) and host-owned pages such as the rtld slot |
| map | `0x3000000000` | 64 GiB | free space for shared memory views |
| modules | `0x7000000000` | 94 MiB | `main`, `sdk`, the NRO slot (`recomp/layout.py` decides the bases) |
| hostfn | `0x7100000000` | 1 MiB | the guest addresses of host functions; never mapped |

mkw-recomp searched for a free place and re-executed itself when the search failed. Fixed places are simpler and
make every log and crash report comparable between runs; the price is that the host must leave that terabyte free.

## Consequence found while building it

Windows' high-entropy ASLR spreads heaps, thread stacks and DLLs over the low terabyte: the first boot failed to
reserve the alias region (`plat_mem_reserve` refused, the address was taken by a host heap). The link now passes
`-Wl,--disable-high-entropy-va` (`tools/build/build.py`); the image stays position independent (DYNAMIC_BASE), so
ordinary ASLR still applies. Linux places nothing there by default (`mmap` with `MAP_FIXED_NOREPLACE` checks).

This also rules out 32-bit Windows: the reservations alone are over 130 GiB of address space
(`docs/dev/reference/build.md#cpu-variants`).

## Revisit if

- a host library or driver needs that range (it would show as a reservation failure naming the region at start);
- a platform (macOS on Apple silicon, a future Deck OS) cannot reserve a fixed range below 2^39.

Code: `runtime/core/memory/mem.c` (`REGIONS`), `runtime/platform/*/plat_*_mem.c`, `recomp/layout.py`.
Reference: `docs/dev/reference/memory.md#regions`.
