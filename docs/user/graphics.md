# Graphics

`--gpu vulkan` (or `MTF_GPU=vulkan`) draws the game on your graphics card with Vulkan; without it the game runs with
no picture (`null`, for tests). You need a GPU and driver with Vulkan 1.3; NVIDIA, AMD and Intel are meant to work
alike, but only an NVIDIA RTX 5080 has been tried so far (`docs/tested/README.md`).

## The picture

The game draws its own picture at its own size (2560x1440), as on the console: no upscaling, no resolution change,
no HDR, no frame generation. It is shown in a window you can resize; the picture keeps its shape (black bars around
it). The window never goes full screen and never takes your mouse or keyboard. Closing it ends the game.

## Options

| Option | What it does |
|---|---|
| `--vsync 1` (default) | frames shown at the console's 60 Hz pace, without tearing |
| `--vsync 0` | frames shown as soon as they are drawn (the game still runs at 60 frames a second: it paces itself) |
| `--vk-devices` | lists your Vulkan GPUs and says whether each can run the game, and why not |
| `--vk-device N` | draws with GPU number N of that list (default: a dedicated GPU first) |
| `--window 0` | no window (for screenshots only) |
| `--shots 120,300` | saves those frames as pictures in `build/screens` (`--shot-dir` changes the folder) |

## If something is wrong

- "lacks ..." when the game starts: your GPU or driver misses something the game needs; the message names it. Update
  the driver, or pick another GPU with `--vk-device`.
- The first time a scene appears it can take a moment longer: the GPU's pipelines are being made and are kept on
  disk (`build/cache`) for the next time.
- The log (`build/logs`) says which GPU was chosen and every feature it lacks, with what the game does instead.

## Known limits

- The practice court's grass may look flatter than on the console: the game's tessellated grass is never drawn
  there, and why is not known yet.
- No full-screen mode yet.
