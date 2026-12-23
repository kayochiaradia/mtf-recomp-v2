# Vulkan formats and the block-linear order

## What it is

(Phase 5c.) NVN's texture and vertex formats as Vulkan's (`runtime/gfx/vk/vk_format.c`), and the block-linear order
the game's textures are stored in, undone on the CPU when a texture is uploaded (`runtime/gfx/vk/vk_swz.c`). With
`--vk-tex-prefetch 1` that CPU work moves off the replay thread, ahead of the texture's first draw
(`#prepared-ahead`).

## How it works

### The format table

One row per NVN format (`nvn.h` `NVNformat`): its name, the Vulkan format of an image of it, its kind (colour,
depth, stencil, compressed, integer, sRGB) and the Vulkan format of a vertex attribute of it. Block sizes come from
the front end's layout table (`nvn_format_bpb`), so the two cannot disagree. Rows of note:

- `*_UI2F` / `*_I2F`: integers converted to float when read as vertex attributes: Vulkan's `USCALED` / `SSCALED`
  (32-bit ones have no Vulkan vertex format; not met).
- `RGBX*`, `BGRX*`: the alpha-less formats as their four-channel Vulkan formats.
- Depth: `DEPTH24_STENCIL8` is `D24_UNORM_S8_UINT` (`D32_SFLOAT_S8_UINT` on a device without it, the capability
  table's d24s8 row); `DEPTH24` is `X8_D24_UNORM_PACK32` (else `D32_SFLOAT`).
- BC1-BC7 (`*_DXT*`, `RGTC*`, `BPTC*`): Vulkan's BC formats (the device must sample them: `vk-caps.md`).
- ASTC (0x79-0x94, 14 block sizes, linear then sRGB): the device's ASTC format where it can sample it; else decoded
  to RGBA8 on the CPU at upload (`vk_astc.c`, ported from mkw-recomp, `THIRD_PARTY_NOTICES.md`). Every desktop GPU
  tested decodes on the CPU.
- A vertex attribute whose format is an integer is read by a pipeline variant with integer inputs
  (`vk-pipelines.md#module-variants`).

### Block-linear order

A block-linear texture is made of GOBs, 64 bytes by 8 rows (512 bytes). GOBs stack into blocks of `2^tile_h` GOBs
down and `2^tile_d` GOBs deep; blocks fill a row of the level, then rows fill a slice. Inside a GOB the 16-byte pieces
come in one of two orders, by the bits of the byte column x (0-63) and the row y (0-7):

| Order | Offset of a 16-byte piece, high bit to low |
|---|---|
| Tegra X1's (a device made with flag 0x10000) | x5 y2 y1 x4 y0 |
| the Switch 2's own (flag clear) | x5 y2 x4 y1 y0 (offset bits 5 and 6 exchanged) |

For the Switch 2 order, four successive rows of the same 16-byte piece are contiguous. The CPU now
unpacks four rows at a time if the full tiled level is available and the byte width is divisible by
64. Any final one to three rows use the row path. The X1 order, partial widths and short storage
keep the existing bounds checks. Run `gfx-vk-swizzle` for both layouts, odd heights, pitches, depth
slices and truncated inputs. See the [court entry measurements](../../research/runtime-review.md#court-entry-follow-up).

The CPU unpacks the four pieces of a complete 64-byte GOB row together. Narrow rows and truncated storage
use per-piece bounds checks. On an i9-11900K (Windows, RTX 5080, driver 621.47, 2026-12-10, base
`0bc8170`), unpacking one synthetic 2560×1440 RGBA8 level into host memory took 3.83 ms before and
1.93 ms after (median of five batches of 20, with byte-for-byte checks). This measures texture conversion.

This game's device has flags 0 (`docs/dev/game/rendering.md`): the Switch 2's order. Fact from nxnative
`docs/reference/nvn-objects.md`, "The Switch 2's order inside a GOB" (MIT; facts only, the code is written here).
Level sizes and offsets are the front end's layout (`nvn_layout.c`). Pitch-linear textures are copied row by row.

### Virtual textures

The front end and the replayer resolve one contiguous mapping at a time. A virtual pool can have a new
physical address every 64 KiB. The first lookup ends at that page boundary even if the logical image
continues. `gfx_gpu_virtual_bytes` bounds the walk to the original virtual pool, including unmapped holes.
`vk_tex_source` gathers each mapped segment in virtual address order **before** the block-linear unpack,
including later layers and levels. An unmapped page reads zero. CPU-write checks use the same source.
A short contiguous pool stays short. The read cannot run on into a neighbouring allocation.

A fresh GPU-only colour storage of at least one sparse page (64 KiB, `NVN_SPARSE_PAGE`) is eligible for a zero clear on a small set of
formats whose numeric zero has zero bits in every stored component. Every mapped byte must be zero,
including the last partially occupied page. A zero prefix needs no temporary buffer. The first nonzero
byte selects the regular upload. Compressed data, including ASTC decoded to RGBA8, keeps its byte path.
Page residency never establishes that a texture is empty.

Most of these bytes were never written by anybody, and reading them makes the system hand out every page first.
`vk_pool_never_written` answers without reading: the pages the system hands out are zero, and they still are when the
CPU's write tracking (`plat_mem_written`) holds no write to them, that tracking was never reset there (a mirror resets
it), and no GPU store reached them in the whole run (`mark_gpu_ever`, by 64 KiB granule, kept when the pool is
finalized). Anything else is "not known" and the bytes are read as above: a host that does not track writes (Linux),
pools read as copies, or a pool that was imported, whose pages count as written. Measured on the court's first picture
(2026-12-22, RTX 5080, six runs alternated): 34, 58 and 63 ms of recording with it, 47, 64 and 68 ms without. Self-test:
`gfx-vk-never-written`.

Run `gfx-vk-virtual-textures` with Vulkan validation. It compares disjoint and continuous storage byte
for byte after GPU readback, including holes, swapped pages, the final byte, multiple layers and mips,
zero contents and 512 KiB of encoded blocks. Cases 7 and 8 use a 128 x 128 RGBA8 sRGB target with its
second mip on a separate page. Case 7 clears the all-zero target. In case 8 a single nonzero final byte
forces an upload. Both cases check the upload count and the readback. The test also reads an unaligned span that reaches beyond
the virtual pool and checks the exact bounded result. The court data are in the
[renderer comparison](../../research/rendering-performance-20261217.md).

### Depth images

With texture prefetch enabled, `vk_tex_note_view` calls `vk_tex_prefetch_depth` when a view is announced.
It queues the shape of a nonempty DEPTH32F or DEPTH16 2D image up to 256 x 256 with one level, layer and
sample. A helper creates and binds an empty image. It needs no guest contents. The reserve holds up to
192 entries across waiting, binding and ready states. Bound memory is limited to the smaller of 16 MiB
and 1/16 of the held-byte cap. `vk_mem_try_image` uses free space in existing device-local blocks only.
It neither allocates a block nor tries another heap. Each present releases up to four unused ready images
once their hints reach 120 presents of age.

At creation, `vk_tex_take_depth` takes a ready image only for the exact Vulkan format, extent and usage.
The request must also specify 2D, depth one, one mip, layer and sample, optimal tiling, exclusive sharing,
undefined initial layout, zero flags and no extension chain. On a miss it cancels one waiting hint of the
same format and dimensions, if present. Ordinary creation proceeds without waiting for an in-flight bind.

When hints were queued, the end-of-run `vk tex prefetch: depth targets` line reports hints queued, images
bound ahead, images taken, eligible misses made on demand, unused images expired, preparations unavailable
(of them: the reserve's byte cap was used up; the device-local heaps were past 70 % of the driver's budget,
which another program on the GPU lowers; the rest the driver or `vk_mem_try_image` refused), peak reserve in
MiB, and hints whose storage already had an image (a hint its own storage will not take; a view of a storage
made earlier). Run `gfx-vk-prefetch-depth` with Vulkan validation to check eligibility, misses (another
size, format or usage counted as one; two layers or levels, samples, linear tiling, a flag or a chained structure
refused before the reserve is looked at, the ready image left in it), exact reuse, the memory cap, expiry and
release at shutdown.

### Large depth targets

A court's first picture makes its shadow maps: one of 7168 x 7168 with 4 levels (274 MB), two of 3584 x 3584 and a few
smaller. Making and binding that much new GPU memory on the replay thread waits for the system's paging. The game
describes those textures about 20 ms before that picture, and `vk_target_ahead.c` makes the empty images in between on
its own thread, `vk-target-ahead`.

- What: a 2D depth texture of one layer, larger than 256 in either direction (the smaller ones are the reserve's above),
  whose storage has no image yet. Another view of the same texture adds nothing. No contents are read.
- The image is described by `vk_tex_image_info`, the code `make_tex` uses, and taken only by a request equal in every
  field. One being made is waited for (made twice, it would take its memory twice). One not begun is left to the replay
  thread and dropped from the list.
- Memory: at most 1/16 of the largest device-local heap waits in the list, and nothing is made that would take the
  heaps past 70 % of the driver's budget. An image nobody took in 120 presents is given back, one a present.
- `--vk-tex-prefetch 0` turns it off with the rest. The end line is `vk targets ahead:`.

Measured (2026-12-22, RTX 5080, NVIDIA 621.47, the court's first picture, three runs each, alternated): recording that
frame took 30, 47 and 50 ms with it and 60, 60 and 104 ms without; all 11 targets were ready in time and none was
wasted (at most 358 MiB held). The spread within each group follows the GPU's own time for that frame (19 or about
50 ms). Self-test: `gfx-vk-target-ahead`.

At court entry on 2026-12-19 (RTX 5080, i9-11900K), one step created 132 small depth images in Tournament
and 127 in Free Play. Binding took about 17 ms. Batching the Vulkan calls did not reduce that time.
The median lead from announcement to use was 40-57 ms across the runs.

What the reserve does in the game, same machine and day (driver 621.47, working tree on `05d5282`, 2560x1440):
the Tournament route ended with 195 hints, 195 bound, 195 taken and none made on demand (8.63 MiB peak
reserve); two Free Play runs on grass ended with 201 and 191 hints, all bound and taken (8.45 and 8.07 MiB).
A replay of 1,601 clay-court frames gave the same 100 pictures byte for byte as the build without the reserve
(upscaler off), with no validation message. The time the reserve saves at court entry is not measured yet: the
machine was busy with other work that day, so a comparison of frame times would not be reliable. Owed on a
quiet machine: the routes `bootTournament` and Free Play, the build before the reserve against the build with
it, alternated, at least three pairs.

### CPU decoding of ASTC

When the GPU needs decoded RGBA8, the replay thread divides a large texture level into strips of whole ASTC block
rows. Each strip uses the serial decoder, including the partial last block at the image edge. The replay thread
decodes one strip and waits for the others before submitting the upload. Helpers start on the first large level,
sleep between uploads and join at backend shutdown. Each lane requires at least 2,048 blocks of work on average.

### Prepared ahead

`--vk-tex-prefetch 1` (the default since 2026-12-11; `runtime/gfx/vk/vk_tex_prefetch.c`). Without it a texture's image is made and filled
at the first draw that binds it: entering a court, one frame made about 500 MiB of images that way, although the game
had built the court on its loader threads seconds before (plano-25 group B, 2026-12-11, i9-11900K, 64 GB, RTX 5080,
NVIDIA 621.47, Windows 11, 2560x1440, Free Play on the Academy clay court, main b0f9815: 496-525 MiB in one frame of
480-630 ms, 375 ms of it recording with every `vk-astc` lane in `decode_block`, then 176-274 ms of GPU). With it:

1. **Queued at the registration.** `nvnTexturePoolRegisterTexture` tells the back end every registration
   (`GfxBackend.texture_registered`, not `RegisterImage`: the GPU writes those). A compressed colour texture (ASTC or
   BC) of one sample, without the display, video decode or sparse flag (the image flag does not count: this game sets
   it on every compressed texture it registers, 5,184 of 5,200 on the court route of 2026-12-11, and a compressed
   format is neither a render target nor a storage image; a copy into one is seen as a GPU write), in a pool that is not virtual (its pages move), whose storage is new, is queued.
   Uncompressed formats never are: a render target, or memory the game also reads through another format, may be one,
   and making its image ahead would change which description makes it. The end line counts each reason.
2. **Prepared by helpers.** Up to seven `vk-tex-prefetch` threads (`--vk-astc-threads` lanes less the replay
   thread; started at the first texture queued; below normal priority; host threads, so no game core is held) read
   the texture's memory and write the bytes `vk_tex_prepare` would upload into host memory (`vk_tex_contents`): ASTC
   decoded where the GPU cannot sample it, everything else unswizzled. Memory is read only once the GPU completed
   every job queued before the registration (a copy into the texture queued earlier is done).
3. **Images made by the replay thread.** At the start of each submission (`vk_exec_record`, after the pools' sync)
   the replay thread makes the images of prepared textures and records their uploads (`vk_tex_adopt`), within a budget
   per present: 2 ms (8 ms while more than 64 wait and presents come within 17.5 ms; 1 ms after a later present) and
   24 MiB staged; the first texture of a present always goes, however large. Nothing is made while the GPU's
   device-local memory use is above 70 % of its budget (`VK_EXT_memory_budget`, checked once a present). Vulkan
   objects are made and commands recorded on the replay thread only.
4. **A first use before that** takes the prepared contents (`vk_tex_prefetch_take`) if they are ready, or reads
   memory as without the option if a helper has not finished: the replay thread never waits for a helper.

Correctness comes first; each case reads memory again as the first use would without the option:

| What changed | How it is seen | What happens |
|---|---|---|
| the CPU wrote the texture (a pool it can access) | the chunk hashes of the memory the contents came from (the 64 KiB chunks of `vk_tex_stale`): the helper hashes before and after its work, the image made ahead keeps them, and its first use hashes again (`vk_tex_stale`) | prepared again, or read again at the first use (counted: "prepared again because memory changed") |
| the GPU will write it (a copy, a storage binding: `vk_pool_wrote` while recording) | the write's job number | a queued or prepared texture waits for that job and is prepared again; an image made ahead and not used yet is read again at its first use after that job (`vk_tex_mark_undrawn`) |
| the host wrote it (`be->host_write`, a movie picture) | the write | prepared again; images already made are marked as before (`vk_tex_host_write`) |
| its pool was finalized | `be->pool` | dropped; a helper reading it stops at its next strip and the finalize waits for it, as for the replay thread making its image (counted, with the time) |

Memory: the prepared bytes not uploaded yet are capped (a dedicated GPU 1/8 of its device-local budget, at most 1 GiB;
any other 1/16, at most 512 MiB): helpers wait while the cap is reached. Contents not made into an image within 1,800
presents are given back; an image made ahead and never used goes with its pool, as any other (`vk-memory.md#textures-given-back`).
The memory account shows the held bytes ("Vulkan back end: textures prepared ahead, not uploaded yet").

The end of the run logs three `vk tex prefetch:` lines: registrations and what was queued or not (and why); how many
were prepared (MiB, the helpers' time), made ahead (MiB as `upload_mib` counts them, the most in one submission),
used, never used, taken at a first use, used before they were prepared; and how many were prepared again because the
memory changed, the writes seen, what was given up, the most held, the waits at the cap, the presents paused for GPU
memory and the finalizes that waited.

Why the helpers unswizzle BC too: `gfx-vk-prefetch-same` logs the CPU cost of one texture. Measured 2026-12-11 (i9-11900K, 64 GB,
RTX 5080, NVIDIA 621.47, Windows 11 Pro 10.0.26200; branch `tex-prefetch` on main 4a992d5, `avx2`, synthetic bytes): a 2048x2048 BC1 texture with
12 levels (2.67 MiB) took 0.48-0.51 ms to unswizzle and 0.09 ms to copy as it is; a 2048x2048 ASTC 6x5 texture (3.59
MiB of blocks) took 17.8 ms to decode on one thread. Unswizzling on the replay thread costs about five times the copy
that remains there. What the court frame gains in the game is not measured yet.

## What the console does

The GPU reads and writes block-linear textures directly and decodes ASTC and BC in hardware.

## What we do the same and where we differ

- The same bytes are read; their order is undone on the CPU at upload, and an image the GPU writes is the texture
  from then on (`vk-backend.md#textures`), so nothing is written back in block-linear order.
- In the practice route on 2026-12-10 (Windows 11, i9-11900K, RTX 5080, driver 621.47, base `0bc8170`),
  the serial decoder took 1,143 and 1,149 ms. Automatic decoding with eight lanes took 199 and 275 ms.
  Each run decoded the same 24.0 million texels. A separate run compared all 24,003,665 texels against serial
  output before upload and found zero differing bytes. These times cover decoding during the route.
- A texture the GPU wrote is not copied back into the game's memory in block-linear order: a CPU read of it through
  its pool reads older bytes. Whether the game does that was not measured; the route's pictures do not show it.
- The console's GPU reads a texture's memory when a draw samples it; without `--vk-tex-prefetch` the image is filled at
  that first draw, with it before (`#prepared-ahead`), and both read memory again when it changed in between. A texture
  registered but never drawn costs, with the option, its image and the helpers' work.

## Options

`--vk-astc-threads 0` uses half the logical processors, clamped to one through eight lanes including the replay
thread. Values 1 through 8 set the maximum lane count explicitly. Native ASTC sampling uses no decoder workers.

`--vk-tex-prefetch` (`MTF_VK_TEX_PREFETCH`, Advanced tab, Memory, applies at the next start): 1 prepares compressed
textures from their registration (`#prepared-ahead`); 0 fills each at its first draw, as before
2026-12-11. 1 is the default: see the measurement below. Its helper count follows `--vk-astc-threads` (lanes less one, one to seven).

## How to test it

Run `gfx-vk-virtual-textures` with validation for the [sparse-page zero-clear cases](#virtual-textures).

`gfx-vk-astc-upload` compares every byte of a split level against the serial decoder across a backend restart.

Self-test `gfx-vk-swizzle`: packing then unpacking a level gives the same rows back, in both GOB orders and for a 3D
level. The live route's pictures (title, court, menu) depend on every format the game uses there.

Prepared ahead (`runtime/tests/test_vk_prefetch.c`, a running back end over the test's own memory; skipped without a
Vulkan device). Every picture is read back from the image and compared byte for byte with the same bytes at another
address that is only described, never registered (the first-use path):

- `gfx-vk-prefetch-same`: ASTC 6x5 and 4x4, BC1 and BC7, with levels and array layers, in a pool the CPU can access and
  in one it cannot: images made ahead at a submission's start; contents taken at a first use; a first use while a
  helper is held on the texture (read from memory). It logs the unswizzle and decode costs above.
- `gfx-vk-prefetch-changed`: bytes changed by the CPU after the helper's work and after the image was made; GPU writes
  into images made ahead and into a texture a helper is holding: each read again, the same picture as the first-use
  path with the new bytes.
- `gfx-vk-prefetch-gone`: a pool finalized while its texture waits for the helper (dropped, nothing waited for) and
  while the helper holds one of its textures (the finalize waits until it lets go); nothing prepared or made.
- `gfx-vk-prefetch-drop`: prepared contents never made into an image given back after N presents (the test's 3);
  an image made ahead and never used counted.
- `gfx-vk-prefetch-budget`: held bytes never past the cap (the helper waits there), one texture a present when the
  present's bytes allow one, nothing made while the GPU's memory is past the share.
- `gfx-vk-prefetch-restart`: the back end ended and made again with the helpers busy, held or idle: no
  `vk-tex-prefetch` thread left, nothing held; with the setting 0 nothing is queued and no helper starts.

The helpers' place is made certain by a hold (a helper stops before it publishes a given texture until a thread waits
for it or the hold is lifted), never by a sleep. The game's court route (`docs/dev/game/routes`) with 0 and 1 is the
proof in the game; not measured yet.

## Known problems

- With `--vk-tex-prefetch 0`, GPUs without native ASTC support wait for CPU decoding at first use.
- Measured 2026-12-11 (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11, 2560x1440, Free Play on the Academy clay court,
  piloted route, commit 6c3f112, one quiet pass, two valid runs a setting; a third round stopped early and is not
  counted): the worst frame entering the court 586 and 539 ms with 0, 209 and 244 ms with 1; GPU memory held at the end
  2,249 and 2,232 MiB with 0, 2,616 and 2,680 MiB with 1 (about 18 % more: of about 1,690 images made ahead about 940
  were never drawn on this route); no device loss; match frames unchanged. The rule set before the pass (no frame after
  600 with more than 8 MiB uploaded and more than 33 ms recorded; memory within 10 %) failed on both counts: 1 or 2
  such frames remain with either setting, and the memory rose more. The owner chose 1 as the default knowing both.
  Other vendors, a GPU with less memory and other courts are not tested.
- With `--vk-tex-prefetch 1` a CPU write into a pool the CPU cannot access, after the registration, is not seen (the
  same as without the option after a first use: such a pool is the GPU's alone on the console).
- No CPU decode of BC textures (a device without BC is refused).

## Code files

`runtime/gfx/vk/vk_tex_source.c` resolves the source bytes before upload. The virtual pool limit comes
from `runtime/gfx/nvn/nvn_pool.c` or `runtime/gfx/replay/replay.c` through the graphics host interface.

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_format.c` | the format table |
| `runtime/gfx/vk/vk_swz.c` | the block-linear order on the CPU |
| `runtime/gfx/vk/vk_astc.c` | the ASTC decoder (ported) |
| `runtime/gfx/vk/vk_astc_workers.c` | schedules independent block rows for large CPU-decoded levels |
| `runtime/gfx/vk/vk_tex_prefetch.c/.h` | textures prepared ahead: the queue, the helpers, the budgets, the end line |
| `runtime/gfx/vk/vk_tex.c` | `vk_tex_contents` (a texture's upload bytes on any thread), `vk_tex_adopt` (an image made ahead) |
