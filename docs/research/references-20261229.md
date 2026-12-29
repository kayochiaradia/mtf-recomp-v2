# Changes read in other projects on 2026-12-29

What the reference clones gained since 2026-12-23, read on that day against this project's `712d584`.

| Project, commit, licence | What it does | Here |
|---|---|---|
| mkw-recomp 417543e1, MIT | An acquire waits 100 ms at most, then none while the display is late | Adapted, [vk-present.md](../dev/reference/vk-present.md#a-display-that-keeps-the-images) |
| totk-pc-recomp 29d8084 and SavageWind bcb17bc, MIT | A refused surface or swapchain is tried again | Ideas, [vk-present.md](../dev/reference/vk-present.md#a-swapchain-refused) |
| mkw-recomp c4e7219f, MIT | A submission refused for memory is made again | Adapted, [vk-backend.md](../dev/reference/vk-backend.md#a-submission-refused-for-memory) |
| mkw-recomp a6734383, 5b210b4e, MIT | A stack that cannot grow waits for memory | Adapted, [memory.md](../dev/reference/memory.md#a-stack-that-cannot-grow) |
| mkw-recomp 4a874bac, 46427e38, c5c2fce4, MIT | Made pictures asked for again; SDL's audio once; `VK_ERROR_UNKNOWN` as a lost GPU | Ideas, our code |
| totk-pc-recomp bd275d33, MIT | The per-thread read event is closed with its thread | Idea, `plat_win32_file.c` |
| super-odyssey-pc-recomp bdcde23, MIT | Bytes written during a host-memory import can be lost on Windows | Confirmed here with its test, [vk-memory.md](../dev/reference/vk-memory.md#bytes-lost-in-an-import) |
| Recompia, GPL | A second try without the Vulkan layers | Idea only, own code, `vk_ctx.c` |
| mkw-recomp 763a0e7d, 601a9752, 88c521f7, MIT | A frozen counter's trigger can fire twice above 60 steps/s | Not checked yet |
| mkw-recomp 24176714, 74279e71, fc0256e4, MIT | A profile (PGO) for the game's own code | Not tried yet |
