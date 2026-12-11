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

The CPU unpacks the four pieces of a complete 64-byte GOB row together. Narrow rows and truncated storage
use per-piece bounds checks. On an i9-11900K (Windows, RTX 5080, driver 621.47, 2026-12-10, base
`0bc8170`), unpacking one synthetic 2560×1440 RGBA8 level into host memory took 3.83 ms before and
1.93 ms after (median of five batches of 20, with byte-for-byte checks). This measures texture conversion.

This game's device has flags 0 (`docs/dev/game/rendering.md`): the Switch 2's order. Fact from nxnative
`docs/reference/nvn-objects.md`, "The Switch 2's order inside a GOB" (MIT; facts only, the code is written here).
Level sizes and offsets are the front end's layout (`nvn_layout.c`). Pitch-linear textures are copied row by row.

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

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_format.c` | the format table |
| `runtime/gfx/vk/vk_swz.c` | the block-linear order on the CPU |
| `runtime/gfx/vk/vk_astc.c` | the ASTC decoder (ported) |
| `runtime/gfx/vk/vk_astc_workers.c` | schedules independent block rows for large CPU-decoded levels |
| `runtime/gfx/vk/vk_tex_prefetch.c/.h` | textures prepared ahead: the queue, the helpers, the budgets, the end line |
| `runtime/gfx/vk/vk_tex.c` | `vk_tex_contents` (a texture's upload bytes on any thread), `vk_tex_adopt` (an image made ahead) |
