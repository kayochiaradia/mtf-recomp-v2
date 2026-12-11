# How other projects use RAM, GPU memory and the CPU

Read 2026-12-07 for the hardware-use work (`../dev/reference/memory-budget.md`, `../dev/reference/vk-memory.md`).
What each source does, and what was done with it here. "Taken" means an idea written anew in this project's code
unless a port is named.

## Sources

| Source | Where | Commit / date | Licence | Use |
|---|---|---|---|---|
| mkw-recomp | https://github.com/adriadam10/mkw-recomp, two local read-only copies | 6de36c19aea8e8818a0b20ae403e7e72a40a162a (2026-12-05) and 97364a250b653bbfb0e747d75cedef3d0c3b2346 (2026-12-04) | MIT, Copyright (c) 2026 Adrià | ideas; no code ported in this work |
| nxnative | local copy | 0dfd81e44fbd5de69312698551dc6e8d42825873 (2026-12-05) | MIT, Copyright (c) 2026 seedds (facts only, by this project's rule) | facts |
| The old Mario Tennis Fever project's notes (`plano-17`, `plano-9`, `plano-18`) | local, read only | 2026-12-04 | this owner's | facts and measurements; nothing copied |
| Longshot | not on this PC when this was written (the copy the old project kept is gone) | b77c2f4 as cited by the old project's `plano-18` | GPL-3 | only what `plano-18` says of it (a budget of its own for mirrors) |
| totk-pc-recomp | not on this PC as a separate copy | | MIT | not read for this work |
| Vulkan specification, `VK_EXT_external_memory_host` | https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_external_memory_host.html | read 2026-12-07 | CC-BY | behaviour |
| Microsoft: `DiscardVirtualMemory`, `OfferVirtualMemory` | https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-discardvirtualmemory, https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-offervirtualmemory | read 2026-12-07 | documentation | behaviour |
| The Old New Thing, 2017-01-13 and 2017-03-17 | https://devblogs.microsoft.com/oldnewthing/20170113-00/?p=95185, https://devblogs.microsoft.com/oldnewthing/20170317-00/?p=95755 | read 2026-12-07 | blog | behaviour |
| Chromium, "Key Concepts in Chrome Memory" | https://chromium.googlesource.com/chromium/src/+/69.0.3466.2/docs/memory/key_concepts.md | read 2026-12-07 | BSD-3 (the document) | terms |

## mkw-recomp

| What it does | Where | Taken here |
|---|---|---|
| One memory account: each pool of the renderer adds to a sum printed beside the driver's count, the rest shown as unaccounted | `runtime/gfx/vk/mem/vk_mem_log.c` | the idea, widened to host RAM by a walk of every committed region (`core/base/mem_account.c`) |
| Device class (integrated or discrete) decides import, mirror or verify | `vk_mem_log.c`, `MKW_MEMORY` | already here (`--vk-pools auto`) |
| The next memory block is allocated ahead on a background thread, none under pressure (usage + 2 blocks over 85% of the budget) | `runtime/gfx/vk/vk_headroom.c` | not taken: no stall from a block allocation was measured here |
| Pools without CPU access that the GPU never resolved have their pages spilled to a file, 32 MiB/s, back on first touch; Linux only, off without write tracking; about 0.8 GB of a race's peak | `runtime/gfx/vk/mem/vk_mem_spill.c`, `runtime/core/memory/memory_spill.c` | not taken. It is the nearest thing to releasing a pool's host pages; it moves them to disk, and only where the driver does not hold them. Here the driver holds imported pages in RAM (measured: `memory-budget.md`) |
| A pool as a driver allocation mapped at the game's address (`VK_EXT_map_memory_placed`), so the game's pages are the buffer's memory | `runtime/gfx/vk/mem/vk_mem_back.c` | not taken: Linux drivers only |
| Textures that can be made again and were idle 1,800 submissions are freed when the device-local blocks pass 90% of the budget, down to 80%; **off by default** (on a 4 GB card the game asked for them again within frames; on Windows the system moves memory out of the GPU instead of failing an allocation, so waiting for a failure is too late) | `runtime/gfx/vk/tex/vk_tex_pressure.c`, `vk_tex_evict.c` | the measurement first: the account's row "(any class) not used for 1,800 jobs". The eviction itself is not written |
| Memory priorities for allocations | `vk_mem_prio.c` | not taken |
| A block left empty is given back | VMA's behaviour, relied on by `vk_tex_pressure.c` | written here for this project's own blocks (`--vk-mem-trim`) |

Its measurements that bear on this game's risks: on an 8 GB card the decoded ASTC textures grew from 491 to 1,798
MiB over a long session and the frame rate fell from 60 to 35-42 fps once the driver's usage reached the budget
(its issue #747, quoted in `vk_tex_pressure.c`).

## nxnative

- A pool's `Finalize` ends the entries of the textures made over it (`docs/reference/memory.md`, "own_pool_finalize"):
  a game that frees pools at scene changes otherwise keeps their GPU objects alive. The Vulkan back end now releases
  those images after their last submission completes. [Texture lifetime](../dev/reference/vk-memory.md#textures-given-back)
- Its periodic memory line names counts of host objects by serial and of freed-but-alive pool buffers, so that growth
  with those counts flat points outside them (`docs/reference/nvn-objects.md`). The same reasoning as "unaccounted".
- On Darwin `mprotect(PROT_NONE)` leaves pages resident and `madvise(MADV_FREE)` on pages that are not writable does
  nothing (`docs/reference/memory.md`): a release path must be measured on each system, not assumed.

## Console mode in other recompilations

MKW's `runtime/sdk/ov/ov_system.c` (97364a25), TotK's `runtime/ov_system.c` (1657c6b4), and Longshot's
`host/nn_applet.c` (8fd3b3be) select the operating profile at startup. The SDK operation and performance
queries return console/boost or handheld/normal. Longshot also chooses its game's handheld output profile.
MTF answers through its existing AM service so both queries and the default display size agree. The 1.1.1
game chooses its own scene size. An explicit PC resolution overrides it at renderer setup
(`../dev/reference/vi.md#native-render-resolution`). These are behavioural references, with no source copied.

## The old project's notes

- `plano-17`: texture prefetch admitted against the Vulkan budget (an eighth of it on a discrete GPU, at most
  1 GiB; a sixteenth on an integrated one, at most 512 MiB), asked every 30 frames. This runtime has no prefetch.
- `plano-18` section 2: 533 MiB of device-local mirrors at one sample, of which 325 MiB were pools never yet bound as
  buffers; its advice was to delay mirrors of pools not yet bound, under pressure only. Here mirrors are made on
  the first read by a draw, so that case does not arise; 209 MiB of mirrors were measured on the practice court.
- `plano-9`: uniform-range sorting and lookups, tens of microseconds a frame: not where this runtime's CPU time goes.

## Windows and Vulkan facts used

- `VK_EXT_external_memory_host`: whether the imported memory holds a reference to the pages is left to the driver.
  Measured here with NVIDIA 621.47: every page of an imported pool is in the working set from the import on,
  written by the game or not.
- `DiscardVirtualMemory` keeps the region committed and its contents become undefined; `OfferVirtualMemory` takes
  the pages out of the working set and makes them inaccessible until `ReclaimVirtualMemory`; `MEM_RESET` alone does
  not take pages out of the working set. None lowers the commit charge; only a decommit does. A page the driver
  holds for an import cannot be given to any of them while the import lives.
- Shared GPU memory is system RAM: a host-visible allocation counted by the driver in the host heap is in the
  process's working set as well.
