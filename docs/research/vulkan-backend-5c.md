# The Vulkan back end: what phase 5c read

What was read for phase 5c (the Vulkan back end, up to the game's pictures), with source, commit and licence. Code
taken is listed in `THIRD_PARTY_NOTICES.md` (mkw-recomp's IABS form and ASTC decoder, Vulkan-Headers); everything else
here is facts or ideas, written as our own code.

## mkw-recomp (`<home>\mkw-recomp-src`, 6de36c19, MIT)

- `sm86/translate/glsl/alu.py`, IABS as `x * sign`: NVIDIA's compiler narrows `abs()` of a small select to 16 bits
  and writes all-zero instruction slots beside it; the GPU executes them and is lost. Ported, then measured here on
  driver 621.47 (`docs/dev/reference/sm86-translator.md#integer-abs`).
- `runtime/gfx/nvn/tex/tex_astc.c` (itself LAS Recomp `runtime/nvn/astc.c` @ da35b83a, MIT): the LDR ASTC decoder,
  copied into `runtime/gfx/vk/vk_astc.c` for devices that cannot sample ASTC (every desktop GPU tested).
- `runtime/gfx/vk/vk_mem_back.c`, `import_host`: a pool's range is committed before it is imported (Windows will not
  import reserved pages). Idea, our code in `runtime/gfx/nvn/nvn_pool.c`.
- `runtime/gfx/nvn/procs/nvn.h`: NVN2's format numbers (`NVN_FORMAT_RGBA_DXT1_SRGB = 0x46`, the same as NVN1), used to
  check that the grass texture really is sRGB DXT1 (it is; the defect was elsewhere, below).
- Its translator reads EXIT by its guard alone, as ours did (`sm86/translate/glsl/thread.py`, `exit`): the defect
  below is in both.

## nxnative (`<home>\MarioKart8DeluxeRecomp\refs\nxnative`; facts only, no code)

- `dm/games/0400D4201C6EA000/README.md` (this game): deferred renderer (albedo and normals, lighting into
  R11G11B10F, the atmosphere, bloom, ACES); the scene at 2048x1152 cropped from a 2560x1440 window there (here the
  scene is 2560x1440: not compared yet); render conditions evaluated as the console does ("off, a rally looks the
  same"); the grass court's tessellated grass (`shader/grass`, hull and domain programs) not drawn there, "the court's
  own texture and stripes draw". The tutorial frame traced here (frame 2500) issues no patch draw at all: its grass is
  the shell program below, not the tessellated one.
- `docs/reference/rendering.md`, "Textures of an sRGB / linear pair over the same storage" (Mario Kart World): two
  NVN textures over one storage in RGBA8 and RGBA8_SRGB share their bytes. The same case broke this game's final
  composite (`docs/dev/symptoms.md`); the fix here is ours (`formats_alias` in `vk_tex.c`).
- `docs/reference/rendering.md`, "sRGB textures loaded and stored raw through an image": NVN's image loads and stores
  convert no sRGB. Not met yet in this game's frames traced here; to keep in mind for the SDF font images.

## The old project (`<home>\MarioTennisFeverRecomp`; consulted only, no code, nothing changed there)

Its pictures and notes were used as an oracle and checked against measurements here. That project is private: the
names below say which note a fact came from, they are not files of this repository.

- Its court pictures: the practice court at 1280x720 with an even green ground under
  the blades. Ours had black holes in about half the ground. Measured here: the grass shell program `8386419e...` is
  drawn 4 instances (0 the ground, 1-3 the blades); with the game's constants (bank 8 words 72-79: 4, 0.69, 0.01, 0.7,
  0.43, 0.14, 0.72, 0, read by the GPU) the ground's test fails on 48-69 % of the albedo texture's texels at every mip
  level, so the console must not end those lanes. The SASS (`tools/shaders/sass_list.py 8386419e`) has `@!P0 EXIT P1`
  after `@P1 KILL`: EXIT's own predicate operand. Fixed in our translator (`sm86-translator.md#exit`).
- Its plano-10 (shaders, samplers and resource use): two 4,096-entry sampler pools (one id space each on the
  console); 1,358 MiB of textures in the court at 1440p. Our sampler ids are interned per state (no shared id space),
  so the pool collision it fixed cannot happen here.
- `tools/xlate/patches/` (its patches over nxnative's Ryujinx translator), each checked against ours:
  - 0015 last frame's position for motion vectors: for its DLSS path; the brief forbids upscalers, not taken.
  - 0016 shared and local memory indices clamped ("NVIDIA's driver loses the device"): we found the shared one
    ourselves (`sm86-translator.md#shared-memory`); our local memory was already clamped (`mem.py`, `LMEM_WORDS`).
  - 0017 / 0018 format-less image access and extended storage formats: our images are declared without a format and
    their device needs are read from the module (`sm86/spirv/features.py`): covered.
  - 0019 a passthrough geometry program's explicit emission forwards only the locations the vertex program writes:
    ours copies all 32 generics (`translate.py`, `passthrough_main`), and the validation run flagged it (06272,
    08743). Handled here per pipeline instead of in the translator: a module variant demotes the inputs the vertex
    program does not write and the outputs nothing reads (`docs/dev/reference/vk-pipelines.md#module-variants`), so one
    module serves every vertex program.
  - 0020 "the game zooms a small shadow cascade with a viewport wider than the device supports": the geometry stage
    corrects the position for a viewport clamped to the device's limits. Measured here (frame 2500 of the tutorial):
    the sun shadow pass uses one viewport of 15,582 x 20,353 at (-5,653, -19,329), inside NVIDIA's limits (32,768,
    bounds +-65,536) but over 16,384, a common limit elsewhere. The court's first frame after its load has a
    54,391 x 61,604 viewport in one shadow pass (690 draws, that frame only: runs L94 and L95), the size plano-13 names; kept
    inside the limits here, the correction not written (`docs/dev/reference/vk-caps.md#viewport-limits`).
- Its memory design (`runtime/vk.h`, read only): on a discrete GPU a VRAM mirror of every pool bound as a buffer,
  made on first use, the GPU's writes going into the mirror and copied back to guest memory at the end of the
  submission; CPU writes found by its own page generations; uniform blocks copied at the submit (`vk_usnap.c`) and the
  copies dropped where the replay writes. Ours keeps the idea of a device-local mirror (measured necessity: about
  20 ms of GPU work a frame on the court read in place, `vk-memory.md#mirrors`) but differs: the GPU writes the import
  itself and the granules it wrote are read in place (nothing written back), CPU writes come from the host's write
  tracking (`GetWriteWatch`), and no uniform snapshot (an experiment copying uniforms to device memory saved only
  about 1.6 ms of the 20).
- Its plano-11 and plano-12 (SDF font storage images): its translator's four compute modules failed `spirv-val`
  for missing format-less image capabilities, then the validation layer flagged float image declarations bound to
  `R32_UINT` views (07753); it typed the images per observed view. Ours declares the images without a format and
  their sampled type from the program (`written`, `u`/`i` types in the interface): the live route under validation
  gives 0 messages (run L91), glyphs drawn.
- Its plano-13 (Free Play and HDR): the game accumulates lighting in floating point and applies its ACES curve
  before an 8-bit SDR picture: no HDR output from the game (nxnative agrees). In Free Play it measured 596 modules,
  among them one tessellation control and one evaluation: the tessellated grass is drawn in a match there, unlike the
  tutorial here. Integer vertex inputs (its commits for locations 14 and others) are the same validation rule as our
  integer-format variants.
- Its plano-16 (a new save's crash after the tutorial): the vertex program `ca81e5db4674dbcf` lost the device
  in its Ryujinx-based translation during the Black Hole Racket unlock; optimising that module fixed it there; the
  driver's faulting instruction was not found. Our route ends at the main menu: that unlock is not reached here (to
  check in a later phase).
- Its plano-17: depth extremes outside 0..1 (it enables unrestricted depth or clamps; ours clamps:
  `vk-backend.md#window-origin`), a texture binding missing in a fragment set, and the warning for a colour output
  without a target in depth passes (ours: fragment variants demote it, so the live route gives 0 messages).

## Measurements of this phase

On the PC of `docs/tested/README.md` (2026-12-07): pool mirrors versus reading in place, copy mode
(`docs/dev/reference/vk-memory.md`); frame times per scene with V-Sync on and off (`vk-present.md#measured`); pipeline
creation with a warm and an empty cache (`vk-pipelines.md`); the 600-frame replay (`replay.md#measured`).
