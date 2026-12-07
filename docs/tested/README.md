# docs/tested

What was run on which machine, GPU and driver, and the result. A device or system not listed here is not tested.
There is no git history yet: each row gives the date of the tree it ran.

## Graphics (phase 5c, the Vulkan back end)

| Date | Machine | GPU, driver | System | What ran | Result |
|---|---|---|---|---|---|
| 2026-12-07 | i9-11900K, 64 GB | RTX 5080 (discrete), NVIDIA 621.47, Vulkan 1.4.357 | Windows 11 Pro 10.0.26200 | every self-test, both CPU variants (`avx2` 64 tests / 2,197 checks, `noavx2` 64 / 2,176; 0 failed); `gfx-vk-replay` in import, mirror and copy pool modes under the validation layer | pass; 0 validation messages |
| 2026-12-07 | same | same | same | a 600-frame capture of the boot replayed (`replay.md#measured`), with the validation layer and with synchronization validation | right picture at frame 599; 0 messages |
| 2026-12-07 | same | same | same | the route to the main menu (`docs/dev/game/routes/main-menu-vk.txt`): title movie, title screen, practice court, main menu with its cards | right (screenshots kept under `build/`); 60 fps in movie, title and menu, 59.9 on the court (`vk-present.md#measured`) |
| 2026-12-07 | same | same | same | the same route under `--vk-validation 1` (`routes/main-menu-vk-validation.txt`, 9,152 frames: every scene) | 0 validation messages |
| 2026-12-07 | same | same | same | the route with `--vk-pools copy` (the fallback for drivers without host import) | right; the court at 50.4 fps (`vk-memory.md`) |
| 2026-12-07 | same, WSL 2 (kernel 6.18.33.2) | llvmpipe (Mesa 25.2.8, LLVM 20.1.2), Vulkan 1.4.318, software | Ubuntu 24.04, clang 18.1.3 | the Linux build, both variants (143 objects each, no warnings; libvpx the distribution's, `build.md`); every self-test (64 each, 0 failed), run again on the final tree, `gfx-vk-*` on llvmpipe (pools read in place: Linux has no write tracking) | pass; `--vk-pools copy` stops with its advice, as designed |

The RTX 5080 is the only Vulkan device on the Windows PC; llvmpipe is the only one in its WSL. The game itself was
not run on Linux: phase 5c's brief asked for the Linux build and the self-tests there.

## Not tested

- AMD and Intel GPUs (discrete and integrated), on any driver: nothing on the default path is NVIDIA-only (the
  capability table tests features, not vendors: `docs/dev/reference/vk-caps.md`), but no run proves it.
- A driver without `VK_EXT_external_memory_host`: the copy mode was run by forcing it on NVIDIA.
- A GPU whose subgroups cannot be 32 lanes running the game (llvmpipe has 8 lanes; it ran the self-tests only).
- Steam Deck, macOS (MoltenVK), ARM PCs.
- Linux running the game; Linux with a hardware GPU.
