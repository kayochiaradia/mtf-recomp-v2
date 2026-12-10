# Vulkan formats and the block-linear order

## What it is

(Phase 5c.) NVN's texture and vertex formats as Vulkan's (`runtime/gfx/vk/vk_format.c`), and the block-linear order
the game's textures are stored in, undone on the CPU when a texture is uploaded (`runtime/gfx/vk/vk_swz.c`).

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

## Options

`--vk-astc-threads 0` uses half the logical processors, clamped to one through eight lanes including the replay
thread. Values 1 through 8 set the maximum lane count explicitly. Native ASTC sampling uses no decoder workers.

## How to test it

`gfx-vk-astc-upload` compares every byte of a split level against the serial decoder across a backend restart.

Self-test `gfx-vk-swizzle`: packing then unpacking a level gives the same rows back, in both GOB orders and for a 3D
level. The live route's pictures (title, court, menu) depend on every format the game uses there.

## Known problems

- GPUs without native ASTC support wait for CPU decoding at first use. Uploads and other work still contribute to
  the court's loading pause.
- No CPU decode of BC textures (a device without BC is refused).

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_format.c` | the format table |
| `runtime/gfx/vk/vk_swz.c` | the block-linear order on the CPU |
| `runtime/gfx/vk/vk_astc.c` | the ASTC decoder (ported) |
| `runtime/gfx/vk/vk_astc_workers.c` | schedules independent block rows for large CPU-decoded levels |
