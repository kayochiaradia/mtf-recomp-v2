# What the game asks of NVN

What Mario Tennis Fever 1.1.1 asked of the NVN2 driver in the boot reached so far (phase 5a: the runtime is the driver,
`docs/decisions/0007-graphics-at-nvn2.md`), from the run of 2026-12-07 02:51:54 (`avx2`, null back end, a capture of up
to 600 frames; the log's `-nvn.tsv` table and the capture file) and five other runs of the same morning. The boot ends
at `aud:u` (`boot.md#the-stop`) before the game loads a shader or presents a frame, so this is the start of its
graphics only. Since phase 5a2 the run goes on to 73 to 75 presents and 89 distinct shaders before the movie decoder stops it
at 1.63 s (`boot.md#the-stop`, `../reference/nvn-objects.md#known-problems`); the tables below are the phase 5a run's.
Since phase 5a3 the game reaches its main menu: `To the main menu` below.

## Procedures

The game asks the driver for every procedure it knows: 1,452 `nvnDeviceGetProcAddress` calls cover all 726 names of
the driver's table, so the names it asks for say nothing about what it uses. What it calls:

| Object | Host procedures called (calls) |
|---|---|
| Device | Initialize 1 (flags 0: no debug layer), GetInteger 92, GetProcAddress 1,452, SetDepthMode 1, SetWindowOriginMode 1, RegisterFastClearColor 9 |
| Memory pool | Initialize 12 (14 in some runs), GetFlags 16, Map 1, MapVirtual 3, GetBufferAddress 0 (1 in some runs) |
| Texture | TextureBuilderGetStorageSize 2, TextureBuilderGetStorageAlignment 3, TextureInitialize 3 (4 in some runs) |
| Pools of descriptors | TexturePoolInitialize 1, SamplerPoolInitialize 1 |
| Sync | SyncInitialize 13 |
| Window, queue | WindowInitialize 1, QueueInitialize 1, QueueSubmitCommands 17, QueueFlush 17, QueueWaitSync 1 |
| Command buffer | Initialize 17, SetMemoryCallback 17, SetMemoryCallbackData 17, AddCommandMemory 17, AddControlMemory 17, SetRecordingMode 17, BeginRecording 17, EndRecording 17, GetCommandMemoryUsed 34, GetControlMemoryUsed 34, SetTexturePool 16, SetSamplerPool 16, SetShaderScratchMemory 1, Finalize 1 |

35 host procedures in all (36 in the runs where the graphics thread gets further before the audio thread ends the
run); none of the 73 trap procedures. The driver's own procedures (kind D, `docs/dev/reference/nvn-objects.md#procedures`)
the game called are not counted: they run as lifted code.

## The window

3 textures of 2560x1440, format 0x38 (RGBA8 sRGB), all 3 active, present interval 1, on a queue of priority 100. The
size does not follow the display's answer: it is 2560x1440 with `tv-lines` 720, 1080, 1440 and 2160 alike
(`docs/dev/reference/vi.md`). No frame is presented before the stop.

## Memory pools

12 pools, 1,138 MiB in all (flags: `NVNmemoryPoolFlags`):

| Pools | Flags | Sizes | Kind |
|---|---|---|---|
| 1 | 0x14 CPU cached, GPU uncached | 18 MiB | CPU-visible |
| 2 | 0x24 CPU cached, GPU cached | 32 MiB, 8 KiB | CPU-visible |
| 1 | 0xa1 CPU no access, GPU cached, compressible | 64 MiB | GPU only |
| 4 | 0x189 CPU and GPU no access, compressible, physical | 64, 64, 256, 128 MiB | physical: storage with no GPU address |
| 4 | 0x2a1 CPU no access, GPU cached, compressible, virtual | 64, 64, 256, 128 MiB | virtual: a GPU address range with no storage |

Three of the virtual pools are mapped, each whole, onto a physical pool of the same size (64, 256 and 128 MiB,
`nvnMemoryPoolMapVirtual`, one request each); the fourth pair (64 MiB) is not mapped before the stop. What the game puts
in them is not known yet: no texture but the window's three is made before the stop.

## Command buffers and queues

17 command buffers, each recorded once and submitted once on the one queue: 16 bind the texture pool and the sampler
pool, 1 sets the shader scratch memory. No draw, dispatch, copy or clear yet. One `nvnQueueWaitSync` waits for a sync
no queue has fenced yet (logged; on one timeline it is not waited, `frame-pipeline.md#syncs`). 9 fast-clear colours are
registered (a compression hint).

## What this means for the Vulkan phase

In the order the game needs them:

1. The window: three 2560x1440 RGBA8 sRGB textures and present interval 1 (60 Hz), presented from the queue.
2. Sparse memory: virtual pools of 64 to 256 MiB whose pages are physical pools' pages, compressible, mapped whole
   in this boot; a GPU address (`0x8000000000` up) that buffers and textures name.
3. Texture and sampler pools bound per command buffer; shader scratch memory.
4. A wait for a sync fenced later, which needs real timelines across queues.
5. The shaders, as soon as the run gets past the audio service: none was loaded here (the SM86 translator is phase
   5b: `#shaders`).

## To the main menu

(Phase 5a3.) The run of 2026-12-07 06:18:24 (`avx2`, null back end, `--seconds 120 --capture 600`, the route
`routes/main-menu-new-save.txt`: the title movie, the title screen, the tutorial's start, the main menu from 44.8 s;
`boot.md#phase-5a3-to-the-main-menu`):

| What | Value |
|---|---|
| procedures | all 726 asked for; 114 host procedures called; 0 traps hit; 9 fast-clear colours registered |
| shaders | 686 distinct, 3,513 program stages looked up; 3,040 texture views and 94 sampler states interned |
| submissions | 20,829 (21,860,629 records) to the null back end; 7,159 presents |
| window | 3 textures of 2560x1440, format 0x38, interval 1; 7,159 presents, 13 a little late (the next slot), 3 a period late or more |
| frames | 16.70 ms apart on average, 89.89 ms the longest, 2,551 presents over 17 ms after the one before (call jitter); presenting thread 1.49 ms of CPU a frame; the main menu (50 to 120 s): 4,200 frames, 60.00 a second, none late |
| host writes (decoded pictures) | 10,142 into NVN pools (the game's texture memory), 5,073 outside any pool |
| process | 106.61 s of CPU in 120 s; memory 1,910 MiB (1,912 at the peak) |

The capture of its first 600 frames (the title movie, to 10.43 s; `boot-20261207-061824-avx2-23516.nvncap`, 2,505.4 MiB
of which 2,480.9 MiB guest memory): 1,817 submissions, 318,820 commands; 206 pools, 53 sparse mappings, 228 texture
views, 39 samplers, 89 shaders (28 vertex, 45 fragment, 16 compute), 81 programs; 924 host writes. Its most frequent
commands: BindUniformBuffer 68,008, BindTexture 45,459, BindVertexBuffer 25,038, DrawElements 15,620, SetViewports
11,941, SetDepthRange 11,941, SetScissor 10,140, SetRenderTargets 9,404, BindProgram 9,061, SetStencilRef 8,398.

The shaders the run dumped (`tools/gfx/shader_stats.py build/shaders`): 686, of them 252 vertex, 290 fragment, 98
geometry, 1 tessellation control, 1 tessellation evaluation, 44 compute; 139,764 instructions (16 bytes each), 116 the
median, 1,328 the most; 642 with a program header. All 686 are in the static census (`#shaders`).

## Shaders

(Phase 5b, 2026-12-07.) Every shader of the game, found without running it by walking each BNSH as its tables say
(`tools/survey/shader_census.py`, `tools/shaders/extract.py`; `sm86-shaders.md#finding-them-the-bnsh-walk`): 161,502
stage records, **35,045 distinct shaders** (35,005 in the archive `42`, 40 only in the NRO; by folder models 26,096,
`ssg_system` 5,331, effects 3,316, `shader/` 138, layouts 124), nxnative's count in every folder; nxnative's own key
gives 35,045 distinct too. Census 166 s, extraction 169 s (16 workers). By stage: 27,944 fragment, 6,915 vertex, 104
geometry (7 of them passthrough), 78 compute, 2 tessellation control, 2 tessellation evaluation; 9,818,088
instructions, 269 shaders with their own constants (c1). The 686 a run dumped are all among them.

Until 2026-12-07 the census searched for anything that looked like a stage record and counted 35,143: 98 more in
`ssg_system`, places that are no descriptor (90 fragment, 5 geometry, 3 vertex keys; 75 of them code with no program
header where it starts, which failed to translate). That was the "98 fewer" nxnative seemed to count.

What they use (`tools/shaders/class_census.py`, `sm86-decoder.md#what-the-game-uses`): 156 instruction classes, 81
mnemonics, 139 opcodes; every word decodes to one class and re-encodes bit for bit.

The translation (`tools/shaders/translate_all.py --shaders build/shaders-static --cli 2000`, 16 workers on 16 logical
CPUs, the Vulkan SDK 1.4.363.0's libshaderc and SPIRV-Tools, Vulkan 1.3 target):

| What | Value |
|---|---|
| translated, compiled and valid | 35,044 of 35,045 |
| failed | 1: `translate: tex_scr_urc_: texture handle in a register` (compute `2e1f4f9c...`, also among the 686), `sm86-translator.md#failures` |
| spirv-val program on a sample | 2,017 of 2,017 agree with the library |
| flow | 30,771 straight (no branch), 3,631 structured and checked on 16 outcome sets, 642 kept as a `switch (pc)`, 0 differences |
| time | 260.0 s in all; per shader on one worker mean 109.3 ms, median 92.3 ms, p95 249.7 ms, the most 1,818 ms; by step (summed over workers) decode 567.6 s, GLSL 407.0 s, libshaderc 2,697.7 s, validation 151.5 s, needs 6.8 s |
| output | 671,277,844 bytes of SPIR-V, 84,532,963 bytes of descriptions (JSON) |

The 686 dumped shaders: 685 translated and valid (290 fragment, 252 vertex, 98 geometry, 44 compute, 1 and 1
tessellation), the same one failing; flow 587 straight, 86 structured, 12 switch, 0 differences; 5.3 s with 16
workers; 9,908,164 bytes of SPIR-V.

What the modules ask of the device (`sm86-interface.md#needs`), shaders per need, of the 35,044:

| Need | Shaders |
|---|---|
| `shaderDemoteToHelperInvocation` | 6,306 |
| `shaderClipDistance` | 4,102 |
| `subgroup:basic` | 433 |
| `subgroup:quad`, `quad_lanes` (derivatives: `SHFL.BFLY 1` and FSWZADD) | 428 |
| `shaderDrawParameters` (the base instance) | 137 |
| `maxPerStageDescriptorSampledImages` and `...Samplers` over 16 (30 at most) | 134 (fragment) |
| `geometryShader` | 104 |
| `maxPerStageDescriptorStorageBuffers` over 4 (13 at most) | 65 (compute) |
| `maxGeometryInputComponents` / `OutputComponents` >= 128 (passthrough) | 7 |
| `warp32` | 5 (2 compute with shuffles and votes; 3 tessellation programs reading the lane id) |
| `tessellationShader` | 4 |
| `shaderStorageImageWriteWithoutFormat` / `ReadWithoutFormat` | 4 / 3 |
| `subgroup:shuffle` | 2 |
| `multiViewport` | 1 |
| `subgroup:ballot` | 1 |

No module needs a vendor extension, float64 or int64. Bindings: 113,893 constant banks (banks 4, 5, 8 and 10 in most),
4,197 bank word views, 137,405 textures (137,316 with their handle in bank 2, 89 of compute in bank 0), 676 storage
buffers (address in bank 0; 176 written), 7 storage images; none bindless; at most 30 textures in one program. 642
programs stay a `switch (pc)`; 87 graphics programs use local memory; 3 compute programs use shared memory (1,024
bytes twice, 256 once).

## The pictures (phase 5c)

With the Vulkan back end (`docs/dev/reference/vk-backend.md`) the route to the main menu
(`routes/main-menu-vk.txt`) draws the title movie, the title screen, the practice court (the beginner tutorial) and
the main menu with its first-visit cards, at the game's own 2560x1440. Measured 2026-12-07 (RTX 5080, NVIDIA
621.47), by `--vk-trace` on the tutorial's frame 2500 and by the end-of-run counters:

- The court is a deferred renderer (nxnative's notes agree: albedo and normals, lighting into R11G11B10F, the
  atmosphere, bloom, ACES to 8-bit sRGB). The [2026-12-17 mode checks](../../research/runtime-review.md#optional-scene-effects-across-modes)
  also found RGBA8 sRGB window textures in practice, Adventure, tournament and doubles. None of those
  routes supplied native HDR display output.
- Shadows: the sun's 1024x1024 map (viewport 15,582 x 20,353 at -5,653, -19,329) and three smaller cascades in layers
  1-3 of one 4-layer array, drawn by one passthrough geometry program fanning each caster out by its viewport mask,
  copy k into layer k (`docs/dev/reference/sm86-translator.md#viewport-mask-and-layer`). The court's first frame after
  its load (frame 2118 in run L94, 2441 in L95: the number depends on the run) has a 54,391 x 61,604 viewport in one
  shadow pass (690 draws in both runs): larger than Vulkan devices allow (`vk-caps.md#viewport-limits`); no later
  frame of the route has one. The tournament's stadium has such passes over its overview and the players'
  introductions (about 300 frames). Since 2026-12-08 the fan-out program corrects its copies; the casters drawn
  without it (vertex programs only) are kept inside the limits (`vk-caps.md#known-problems`).
- The court's grass is a shell program (vertex `c56e6fdc...`, fragment `c3c90137...` / `8386419e...`) drawn as 4
  instances: 0 the ground, 1-3 the blades, an alpha test per layer (the game's constants 4, 0.69, 0.01, 0.7, 0.43,
  0.14, 0.72, 0). The tessellated grass programs (vertex `143c6493...`, control `d2c0871c...`, evaluation
  `5db2b7a4...`, geometry `bf00a0b1...`, fragment `61f2a451...`) belong to the stadium courts: the tutorial's court
  makes them at its load and never binds them (0 binds, 0 patch draws, 0 indirect draws over 1,671,682 draws of the
  route); the tournament's stadium draws them only with `DrawElementsIndirect`, one quad patch (4 16-bit indices) as
  447 instances in the record the game wrote, 479 to 1,152 such draws in a run of the tournament route to the first
  match's player introductions (the number follows how far the run gets; `vk-backend.md#indirect-draws`). Traced
  (2026-12-08): one such draw in a frame of the stadium's overview, into the G-buffer with the depth test on, and none
  in a close-up of Mario's introduction. What they add to the picture is not known: the introductions' close-ups
  are the same with them and without them (`--vk-indirect-draws 0`, the one still scene of both runs matched frame
  for frame: 0.6 to 0.9 of 255 on average, the crowd and a speech bubble), the bladed grass of those close-ups is the
  shell program's, and the traced court pixel of the overview is not written by them. The control program hands one
  per-patch generic to the evaluation program (`sm86-translator.md#attributes`).
- Render conditions: the route calls `SetRenderEnableConditional` 146,548 times and `ResetCounter` 301,732 times; this
  back end draws every draw and reads counters as 0 (`vk-backend.md#known-problems`). With real counts (tried on
  2026-12-08, commit 44b2e56, taken out again) the practice route made 722,781 samples-passed reports and 74,544
  conditions in 97 s, and every condition read a report the GPU had not done yet, so 0 draws were turned off and the
  pictures were the same. nxnative's notes for this game say a rally looks the same with them off.
- 378 distinct shaders and 324 pipelines on the whole route; GPU work 0.5-2 ms a frame (`vk-present.md#measured`).

Screenshots of these scenes are game content: they stay under `build/`.

### Grass at the service line

On the grass Stadium court in Free Play, the 1.1.1 game read `parameter/grass.cbin`, its grass shader archive
(`shader/grass/grass.narc`) and `texture/grass/squeeze.ntex` while loading the court. The shader archive names
`uniform_squeeze_texture`. In a live service sequence the Vulkan trace at frame 6,610 recorded an indirect
grass draw with tessellation and geometry stages (vertex key starting `143c6493`, fragment `61f2a451`).
The skipped compute key starting `2e1f4f9c` resolves to `shader/audience/audience_compute.narc`.
The [December 17 replay](../../research/runtime-review.md#compute-texture-follow-up) ran that shader after
the translator learned to follow the indexed texture handle and propagate the uniform carry.

The game also loaded footprint parameters and shoe textures. Frames 5,800 and 8,440 were aligned using court
markings and other stationary features to compare the same area through several points. No persistent bare
patch at the service position could be verified in that interval. Loading a footprint texture or issuing the
grass draw alone does not establish whether wear accumulates over a full match.

## The grass and the footprints

The grass program samples two 1024x1024 maps the game owns: a squeeze map (signed RGBA8; its x and y bend the blade
tips) and a mask map (which blade type grows at a point, or none). On a tennis court the game clears each once, the
squeeze map to (0, 0, 1, 1) and the mask to (3/255, 3/255, 0, 0), and draws into neither again: the pass that stamps
the squeeze brush runs only when the stage has a level object, which a stage whose path holds `/court/` never has, and
that pass erases the previous frame's stamps before drawing the current ones, so it bends blades under something and
keeps no wear. Both maps staying uniform through a match is therefore the game's behaviour, not a lost draw.

Footprint decals are another system: the step handler adds one only on two court ids (the Stadium's clay is one), so
clay shows them and grass does not.

Measured 2026-12-11 at ab0c871 (i9-11900K, RTX 5080, driver 621.47), Free Play on the Stadium, the player run left
and right for 20 points: with `--fnprof 1`, on grass the squeeze job ran every frame (3,345 times), the step handler
60 times, the footprint adder 0 times; on clay the adder ran 80 times and the footprint draw 1,969 times. A frame
traced with `--vk-trace` on each: 9 decal draws on clay, none on grass, both grass maps at their clear colours.
What the console shows on grass was not captured.

## Scene, post-processing and the presentation crop

On 2026-12-14, two Windows Free Play runs on Academy clay used the same docked 2560×1440 serve view.
Both the FXAA-on and FXAA-off runs sampled 2560×1440 into 2560×1440. Across 450 native-pixel columns
on the near baseline, the width at half the local green-channel contrast averaged 11.39 pixels with
FXAA and 11.38 without. The two edges together averaged 0.92 intermediate-brightness pixels per column
with FXAA and 0.03 without (10–90% of the local contrast). This comparison measures a stationary line.

In a separate route Luigi served and let the opponent score. Consecutive Vulkan screenshots cover the
score and the medal transition into the replay. At frame 6288 the wide court is behind the medal. At 6298
and 6304 both cameras are visible, and by 6310 the close camera shows the replay alone. The overlap is
present in the rendered images before display, in a run using the game's compositor. These observations
apply to this transition; other cuts and display-side effects were not measured.

On 2026-12-11 the Windows 11 i9-11900K / RTX 5080 PC (NVIDIA 621.47) ran the 1.1.1 tournament serve route
offscreen with the AVX2 runtime of `bb286ac` and the pipeline list of `67fe53c`. At frame 5,500 the player was
waiting to serve. Both runs below used the handheld profile with automatic scene scale. Only `output-lines` changed.
The same 2560×1440 window allocation served two different pictures.

| Observation at the serve | Explicit 1440 lines | Game-selected output |
|---|---:|---:|
| Linear scene sampled by the tone mapper | 2560×1440 | 1920×1080 |
| Bloom sampled by the tone mapper | 640×360 | 480×270 |
| Tone-mapped target and FXAA source | 2560×1440 | 1920×1080 |
| FXAA target allocation | 2560×1440 | 2560×1440 |
| FXAA viewport and main scoreboard viewport | 2560×1440 | 1920×1080 |
| Late depth-tested inset viewport, width × height | about 533×533 | 400×400 |
| Presented crop, origin (0,0) | 2560×1440 | 1920×1080 |

Two more runs forced the scene to 100%, one at each output setting. Both then sampled a 2560×1440
tone-mapped image and presented the full 2560×1440 crop. At this serve, selecting an explicit 1440-line output
and selecting the game's own output had different effects with automatic scaling enabled.

Bloom and tone mapping followed the scene size. In the smaller case the FXAA draw wrote into the upper-left
1920×1080 of the window image. The game used that rectangle for the subsequent HUD and requested that crop at
present. Replacing the FXAA sampler alone would therefore leave the HUD and the present using the smaller rectangle.
An experiment that writes a reconstructed 2560×1440 picture must also check the later draws, the inset, reads back
from the window image and the final crop. The two dimensions in the composite log describe the source and target
allocations. The viewport and present record establish the active picture size.

Use `tools/gfx/frame_passes.py` on the full log to follow the last bloom pass into the tone mapper and its colour
view into the FXAA sampler. The colour targets and their sampled views can use different formats over the same
storage. The clay (frame 9,500) and grass (6,610) traces also contain six depth-tested draws to a small viewport
after FXAA and then 114 draws to the main viewport. Frame 3,400 in the earlier capture has seven final draws.
These counts identify examples for comparisons. They depend on the scene and its visible UI.

Two other frames on the handheld automatic route illustrate why the court composite alone cannot classify the
whole picture. A screenshot at each traced present identifies the screen.

- Opening movie (frame 300). After the FXAA draw, two buffer-to-texture copies supply 2560×1440 and 1280×720
  planes. A subsequent draw samples both planes, followed by eight overlay draws. Applying a temporal filter at
  the court composite would precede the visible movie.
- Character selection (frame 3,100). After the background composite and the first UI draws, a 2048×2048 depth pass
  precedes 30 draws into the window with viewport (311, −40), 1454×1080. A draw into a 1120×962 target samples
  the window colour and depth. A subsequent draw composites the result into the window, followed later by the
  character grid and text. The character preview needs its own rendering history.

The same route with the scene forced to 100% also reached the point replay after the scripted serve. The adjacent
screenshots show the camera following the point and the skip-replay prompt at frame 6,450. Its 642 draws include
the court tone map, FXAA, seven subsequent window draws, the depth-tested inset and 29 final window draws.
The replay therefore uses the court composite from another camera. A temporal renderer needs to detect the camera
cut even when the composite and output extent stay the same. This single-frame trace establishes the pass order
inside the replay. Timing the first frame of the cut requires consecutive observations.

### Doubles framing and the first window read

Measured on 2026-12-11 with 1.1.1, Windows 11, i9-11900K and RTX 5080, driver 621.47, using `62e2bf5` with
the frame-trace changes described here. Run `--pad-script docs/dev/game/routes/doubles-serve-vk.txt` on a copy
of a save past the tutorial, with `--output-lines game --scene-scale game` (measured as `--game-scene-scale 1`,
its old name). Repeat with `--console-mode docked`
and `handheld`. Free Play can select different CPU opponents. Identify the shot by the camera, prompt and score.

At the waiting serve on the Academy hard court (frame 8,900), each final screenshot was resized to the same
800×450 coordinate system. Local RGB patches matched at the same position for Peach's shoes, both net posts and
both scores. Toad's cap moved one pixel on each axis between the two idle poses. The near left corner projects
outside this camera. After playing the first point with A, the receiving camera showed all four corners at 1–0
(docked frame 7,224, handheld 7,100 in separate runs). Fitting straight lines through the white doubles sidelines
and baselines gave the following intersections in that same coordinate system, measured from the top left.

| Court corner | Docked (x, y) | Handheld (x, y) |
|---|---:|---:|
| Far left | 296.6, 110.2 | 296.6, 109.9 |
| Far right | 547.2, 109.9 | 547.2, 109.7 |
| Near left | 153.9, 307.5 | 153.6, 307.3 |
| Near right | 751.9, 307.5 | 752.1, 307.2 |

At the waiting serve, `--vk-trace 9000` showed a layer request of 2560×1440 in both profiles. The first sampled
read of window colour after FXAA used an sRGB view over the same storage as the colour target. Its destination
used half the active scene width and height. The bounds below come from the nonblack RGB pixels in the view
dumps at present. In each case the visible court reached the measured bottom and right edges.

| Observation (origin 0,0) | Docked | Handheld |
|---|---:|---:|
| FXAA source, device viewport extent and scissor | 2560×1440 | 1920×1080 |
| Window allocation sampled by the first reader | 2560×1440 | 2560×1440 |
| First reader's viewport and target | 1280×720 | 960×540 |
| Picture inside that target | 1280×720 | 720×405 |
| Presented crop | 2560×1440 | 1920×1080 |

The handheld read includes the unused right and bottom of the window image. Its picture occupies 75% of each
target dimension even though the read pass has a full-target scissor. This is the first observed downstream
consumer whose image coordinates would change if a reconstruction filled the window. A test of that change
needs to inspect this intermediate image as well as the final scoreboard.

In a handheld doubles rally, the consecutive screenshots at frames 6,550–6,600 included the close-up labelled
“Golpe eufórico”, the impact ring, and the return to the wide court. With `--vk-trace-shots 1`, all 51 frames
had the same FXAA input extent, output viewport, scissor and crop as the waiting handheld serve. In every frame
the first sampled window read used the same fragment shader and the same 960×540 destination. This identifies
the read across the camera transition. The 720×405 pixel-content measurement above comes from the serve's full
texture dump. Frame dimensions alone cannot identify the change of camera.

The Vulkan view contract keeps allocation extent and active rectangle for each image. The 720×405 measurement
belongs to the first reader at this serve. Its viewport alone cannot establish that content rectangle in another
frame. The shared court composite also cannot distinguish the replay camera from the serve camera.
[Per-view contract and recognition](../reference/vk-backend.md#the-per-view-contract).

## Temporal census by screen family

Each row below is a route check for `--vk-temporal-facts N` (it records `--vk-temporal-frames` frames, 600 by default,
from frame N). The Free Play grass match has the first measured interval below.
The frame numbers identify earlier route observations. Confirm the picture before labelling an interval.
Use a copy of a save past the tutorial. Record the build commit, machine, GPU, driver, date, route, frame range,
console mode and output/scene settings with the resulting local table.

| Family or pass | Where to capture | Prediction or question for the first census |
|---|---|---|
| Tournament singles, waiting serve and rally | `routes/tournament-serve-vk.txt`, around frame 5,500 | VS c5 bound at 0x400 bytes, combined VP in the first four rows. Test/compare/clear and actual depth format must agree across scene writers. The clay trace predicts format 129 (D24S8), LESS and clear 1. Check the grass route independently. Expect c6/c7 on player draws and about 34 c13 draws for one crowd program per comparable frame. The older estimate of about 221 object-motion draws/frame is a comparison point. |
| Court pan, point replay and camera transition | Same route through the point replay, around frame 6,450 | Start the census at the pan. Check 32 consecutive moving frames for the previous VP or bone in each 64-byte slot of c5/c6/c7. A repeatable match changes the source of history. With enough distinct motion and no match, keep the prior transforms on the PC in a later stage. A static camera leaves the experiment open. Compare object-address and buffer/program/ordinal stability across 600 consecutive frames. |
| Doubles and special shot | `routes/doubles-serve-vk.txt`, handheld and docked, serve around 8,900 and a rally | Check two court profiles, bloom and tone-map dimensions, exposure candidate FS c5 word 0, the post-FXAA inset and the first half-size window reader. Re-identify the Fever close-up in motion. A shared compositor and equal dimensions can span a camera cut. |
| Late inset and character selection | Tournament route, selection around 3,100, then the scoreboard at the serve | Keep the 2048² depth-only pass and subsequent window character preview distinct. Check the late depth-tested inset separately from the main HUD, including a HUD draw that merely binds scene depth. |
| Opening movie and menus | Tournament route, movie around frame 300 and the main menu | Identify the window compositor and its later video and overlay draws. A background composite alone gives no evidence of a 3D camera in the visible movie. |
| Split screen, Adventure, intros and other special shots | Fresh annotated captures, two to four local players for split screen | Split screen with two players was captured on 2026-12-30: one view after another on the same S and L, S cleared between them, each with its own camera, post-processing and composite ([split screen](../reference/vk-backend.md#split-screen)). Three and four players and Adventure: not captured. |

Compare matching pictures and draw counts with the census off/on. Investigate discrepancies before using the
table for jitter or motion vectors. Include unknown draws and stationary intervals in the results. Full command,
column definitions and synthetic checks are in [Temporal census](../reference/vk-backend.md#temporal-census).

### Free Play grass match

On 2026-12-12 at `03f0400`, frames 6,300 through 6,419, 2560x1440, RTX 5080 (CPU and driver
unrecorded for this capture), the 120 presents contain 173,293 draw commands. The report produces 39
families by attachment format and extent. Summed by pass kind, their vertex Position counts are

| Pass kind | Draws | Draws/frame | Unknown |
|---|---:|---:|---:|
| Shadow cascade | 84,767 | 706.39 | 21,902 |
| Other depth-only | 600 | 5.00 | 240 |
| Main scene | 47,190 | 393.25 | 27,174 |
| Composite and its source writer | 240 | 2.00 | 0 |
| Late UI including inset | 13,196 | 109.97 | 10,110 |
| Auxiliary colour with depth | 21,841 | 182.01 | 17,517 |
| Auxiliary colour without depth | 5,459 | 45.49 | 361 |

Of 77,304 unknowns, 76,943 have depth attached. The four-layer shadow map accounts for 21,754 and the
single-layer map for 148. The main scene's four-target pass accounts for 23,272. Across the capture,
82,179 draws have the resolved c5+c6 position mask. There are 216 unknown NVN programs and 132 distinct
vertex keys. The largest program contributes 11,477 draws. The largest 105 reach 69,646 (90.09%).

| Declared VS banks on unknown draws | Count |
|---|---:|
| c5+c7+c12 | 26,752 |
| c5+c7 | 21,994 |
| c5+c7+c8+c12 | 13,225 |
| c1+c3 | 4,773 |
| c3 | 4,303 |
| c8+c9+c10 | 2,273 |
| c0+c13 | 2,133 |
| c0+c3+c4 | 1,035 |
| c5+c10 | 622 |
| c8+c9+c10+c15 | 185 |
| c8+c9+c10+c12 | 9 |

All 77,304 lack resolved attributes. Vertex is the last pre-raster stage on 55,550 of them and
geometry on 21,754. Of the unknown draws, 61,971 declare c7. All 76,943 depth-attached unknowns
have c7 bound (288 to 5,568 bytes). The largest recorded c5, c6 and c13 ranges among these draws
are 1,024, 256 and 256 bytes respectively. Across all draws, zero recorded VS ranges exceed 8 KiB.
The writer computed the masks before attempting the snapshots. This proves zero position failures from the copy limit. The old rows record no analysis reason, so they cannot distinguish
skinning, calls, branches or other causes. The second capture at `c59cc3a` recorded reasons.

The same grass route and 120-frame interval produced 193,861 draws in the second capture. The path-exact
analysis resolved 100,002. Of the 93,859 unknowns, 86,074 stopped at a branch, 5,289 at a loop and 2,496
at a resource. About 77% of unknown draws declared c7. These counts describe the recorded draws.
The TSV stores shader keys and interface masks. Repeating the route with possible inputs enabled in the
census is needed to measure live coverage and compare matched pictures.

On 2026-12-12 a CPU-only Windows scan (worktree based on `c59cc3a`) covered the two configured shader packs,
using runtime search order and counting each vertex key once. All 6,915 distinct vertex programs had resolved
possible inputs, across 27 bank masks. Of these, 2,835 also had exact masks. Their possible and exact bank, attribute
and built-in masks agreed in all 2,835 cases. The three largest groups were c5+c6 (2,552 programs), c8+c9+c10
(1,775) and c5+c7 (1,471). All 193,861 draw rows in the second capture matched a resolved cached vertex key.
Live draw-weighted coverage with the new recorder still needs the repeated route.

### Court camera block

On 2026-12-12 the third grass Free Play census (`a54b1e7`, frames 6300–6419, Windows x86-64-v3,
GeForce RTX 5080, NVIDIA 621.47, 2560×1440) recorded 120 presented frames. Follow the compositor to its
scene depth attachment, select the first depth-testing, depth-writing vertex draw whose position reads
`c5=0..64`, and resolve same-frame bank references. In every frame the *first* scene-depth writer used c13
for position. Its bound c5 was orthographic in 113 frames and matched the later perspective VP in seven.

All 120 selected VS c5 blocks were 0x400 bytes. Their little-endian float4s are consecutive **rows** multiplying
column vectors. Offsets below are bytes from the start of the bound range.

| Offset | Field | Check over all frames |
|---|---|---|
| 0x000 | Four rows of unjittered view-projection | Largest elementwise error against projection times view below 0.0000008 |
| 0x080 | World eye XYZ, homogeneous W | XYZ agrees with inverse-view translation within 0.000004 |
| 0x090 | Three affine rows of world-to-view | Implicit last row (0,0,0,1) |
| 0x0c0 | Three affine rows of view-to-world | Largest difference from the inverse of the stored view below 0.000005 |
| 0x0f0 | Four inverse-projection rows | Largest difference from the inverse of projection below 0.0000002 |
| 0x130 | Four perspective projection rows | Right-handed, clip W = minus view Z. Near approximately 0.1 world unit, infinite far. |

Viewport zero had signed height −1440, device depth 0..1, clip −w..w, D24S8 (format 129), LESS, clear 1.
The census summary leaves the clear unknown for a multi-viewport draw. The underlying clear row covers the
entire depth view and viewport zero's scissor in each frame. These observations establish the layout for this
camera family. The meaning of the other block bytes and the camera layout in other families remain unverified.
See [Camera mathematics](../reference/vk-backend.md#camera-mathematics) for the measured frame deltas.

## How this was measured

```
build/bin/avx2/mtf-recomp.exe --capture 600
uv run python tools/gfx/capture_read.py build/captures/<run>.nvncap
```

The call counts are the log's `<run>-nvn.tsv`; the pools and mappings are the capture's POOL and MAP records, read
with `tools/gfx/capture_read.py` (`read()`).

The shaders (the Vulkan SDK; the decoding is the project's own table, decision 0010, no specification needed):

```
uv run python tools/survey/shader_census.py --dump build/shaders
uv run python tools/shaders/extract.py
uv run python tools/shaders/class_census.py
uv run python tools/shaders/translate_all.py --shaders build/shaders-static --cli 2000
```

The binding and state counts are read from the descriptions under `build/sm86/out/shaders-static`.

## Known problems

- The tables above `To the main menu` are from before the game's first shader and first frame.
- `nvnDeviceGetInteger`'s 92 calls are counted, not listed by item.
- The old tutorial comparison showed the shell without upright tufts. In Free Play a geometry
  program lost every blade because the [indexed constant load](../reference/sm86-translator.md#indexed-constant-banks)
  read outside the driver bank and selected no grass material. The [measured draw](../../research/rendering-performance-20261217.md#the-missing-grass-draw)
  emits upright tufts after retranslation. A matching console capture is still unavailable.
- The scene is drawn at 2560x1440 here; nxnative's notes give 2048x1152 cropped from a 2560x1440 window there. Not
  compared yet.
