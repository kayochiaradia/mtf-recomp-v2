# The player's settings: how each one's effect was proven

One row per setting of the menu (`../dev/reference/settings.md`): whether it applies at once or after a restart, where
its module reads it, and what was run to prove it. Literal: a test named here ran and passed on the date and tree
given; anything else says "not proven yet". The game was not run for any row: every proof below is a self-test
(`mtf-recomp-selftest --selftest`) with no game files.

Ran 2026-12-08 on commit ab79381 (branch `menu-settings`), both CPU variants through the gate (`avx2` 103 self-tests,
3,585 checks; `noavx2` 103, 3,580; 0 failed), on the Windows PC of this folder's `README.md` (i9-11900K, RTX 5080,
Windows 11 Pro 10.0.26200). The two kinds of proof:

- **Saved, read at the next start**: `settings-next-start` sets the row through the menu (`cfg_menu_set`), makes a
  second store as a start makes it (the modules' part registered as `main.c` does, then the file read) and finds the
  value there, from `settings.toml:N`. It proves the value reaches what the module reads (`cfg_int`, `cfg_bool`,
  `cfg_str`, or the module's copy); it does not prove what the module does with it.
- **Its effect**: a self-test that runs the module's own code with the value. Where none exists the row says what
  would prove it.

| Setting | Applies | Read where | Saved, read at the next start | Its effect in the module |
|---|---|---|---|---|
| `vsync` | restart | `runtime/app/main.c` (the Vulkan back end's `VkConfig` at the start; the replay's options), then `vk_present.c` | `settings-next-start` | not proven yet: needs a game run through the menu (M3) |
| `vk-device` | restart | `main.c` (`VkConfig`), then `vk_ctx.c` `pick` | not proven: its only own choice is the default, and no GPU list is provided yet | not proven yet: needs a PC with two GPUs and the list hook (M2) |
| `audio-output` | restart | `runtime/audio/adsp.c` `adsp_register` | `settings-next-start` | partly: `audio-layout` reads each value (`layout_parse`, the channel counts); `audio-adsp` mixes for stereo and 5.1 given the layout directly, not through the setting. Through the setting: not proven yet, needs a game run (M3) |
| `keyboard` | restart | `runtime/input/input.c` `input_start` | `settings-next-start` | not proven yet: needs a game run through the menu (M3) |
| `keyboard-map` | restart | `input.c` `input_start` (`pad_keyboard_new`), `runtime/sdk/services/pl_buttons.c` (the keys' icons) | `settings-next-start` | partly: `input-maps` reads a map's text (`pad_map_keyboard`); `settings-players` shows a map that does not read refused by the menu and by the file. The keys playing: not proven yet (M3) |
| `face-buttons` | restart | `runtime/input/pad_sdl.c` (a gamepad's buttons, at the start), `input.c` `input_player1_look` (the button icons) | `settings-next-start` (also `input_player1_look` gives `position` at the next start) | partly: `input-look` (player 1's look follows the value). A gamepad's buttons: not proven yet, no gamepad on the test PC |
| `button-glyphs` | restart | `pl_buttons.c`, once when the game first asks for the fonts | `settings-next-start` | partly: `services-pl` serves the fonts with `nintendo` set through the setting; `services-pl-parts` applies the other families directly, not through the setting. Not proven yet through the menu (M3) |
| `vibration` | live | `runtime/input/npad.c`: npad's copy, set by its applier, read by `hid_npad_vibrate` at each rumble; `pad_sdl.c` at the start (with `hd-rumble`, whether to load RenHDrum) | `settings-next-start` (npad's copy is 0 after the file is read) | `settings-live-rows` (the menu's change reaches npad's copy at once, restore brings it back); `input-hid-service` (with vibration off no rumble value reaches the test's pad). A real controller: not proven yet, no gamepad on the test PC |
| `hd-rumble` | restart | `pad_sdl.c` `load_renhdrum` | `settings-next-start` | not proven yet: needs RenHDrum and a controller with HD rumble |
| `player1`..`player4` | restart | `input.c` `read_players` (`input_check_options`, `input_start`) | `settings-next-start` (player 1 the keyboard, players 2 to 4 nobody; `input_check_options` accepts that start) | partly: `input-players` (the values read, two players naming one controller refused); `settings-players` (the menu and the file refuse a controller another player names, and the start that follows is accepted). Who plays which player: not proven yet (M3) |
| `language` | restart | `runtime/sdk/services/system_settings.c` `settings_language`, once | `settings-next-start` | `services-language` (the option set by the self-tests' runner, `fr-CA`, is the system language) and `services-application` (`GetDesiredLanguage` answers it); the language tags and the console's codes. Through the menu: not proven yet (M3) |
| `vk-indirect-draws` | restart | `runtime/gfx/vk/vk_exec_indirect.c` `vk_indirect_check` (a static copy at the first draw) | `settings-next-start` | not proven yet: needs a game run through the menu (M3) |
| `vk-unwritten-inputs` | restart | `vk_pipe.c` `stage_module` (a static copy at the first program) | `settings-next-start` | not proven yet (M3) |
| `vk-viewport-fix` | restart | `vk_exec.c` `viewports` (a static copy at the first draw) | `settings-next-start` | not proven yet (M3) |
| `vk-pools-lazy` | restart | `vk_pool.c` `vk_pool_made` (a static copy at the first pool) | `settings-next-start` | not proven yet (M3) |
| `vk-mem-trim` | restart | `vk_mem.c` `trim_on` (a static copy) | `settings-next-start` (`cfg_bool` gives 0 at the next start) | not proven yet (M3) |
| `vk-prewarm` | restart | `vk_pipe.c` `vk_pipe_cache_load` (at the back end's start: the key list read, the prewarm's threads started) | `settings-next-start` | `gfx-vk-prewarm` (2026-12-08): with 1 the listed pipelines are made before the draws and the draws take them; game runs on three routes with 0 and 1 (`../dev/reference/vk-pipelines.md#made-ahead`) |
| `vk-translate` | restart | `main.c` (`VkConfig`), then `vk_shader.c` | `settings-next-start` | not proven yet (M3) |
| `vk-serial` | restart | `main.c` (`VkConfig`), then `vk_sync.c`, `vk_caps.c` | `settings-next-start` | not proven yet (M3) |
| `vk-validation` | restart | `main.c` (`VkConfig`): the Vulkan instance | `settings-next-start` | the gate's step 7 runs `gfx-vk-replay` with `--vk-validation 1` (the command line, not the setting). Through the setting: not proven yet (M3) |
| `hid-batch` | restart | `runtime/input/hid_shmem.c` `hid_shmem_batch` (a static copy) | `settings-next-start` | not proven yet (M3) |
| `ipc-yield` | live | `runtime/core/kernel/kern_ipc.c`: the kernel's copy, set by its applier, read once per IPC request (`ipc_send_sync`) | `settings-next-start` (the kernel's copy is 0 after the file is read) | `settings-live-rows` (the menu's change reaches the kernel's copy at once). What the yield changes in a run: not proven yet (M3) |

The rows `players` (the players' page), `amiibo` (the amiibo page, M3) and the keyboard's keys page are links with no
value of their own.

## Could become live

The modules of `runtime/gfx` and `runtime/video` were not edited in this stage, so their settings apply after a
restart. With a small applier on their side (an atomic copy taken at the start and set by `cfg_watch`, in place of the
static copy), these could apply at once; each needs its owner's check that work already made with the old value stays
right:

| Setting | File, function | What to check |
|---|---|---|
| `vk-indirect-draws` | `vk_exec_indirect.c`, `vk_indirect_check` | a draw already recorded keeps its plan |
| `vk-viewport-fix` | `vk_exec.c`, `viewports` | programs already built with the viewport fix binding |
| `vk-mem-trim` | `vk_mem.c`, `trim_on` | none known |
| `vk-translate` | `vk_shader.c` (`g_vkcfg.translate`) | whether the translator's worker exists when the run started with 0 |
| `vk-serial` | `vk_sync.c` (`g_vkcfg.serial`) | `vk_caps.c` reads it once at the device's creation (NVIDIA's diagnostics) |
| `vsync` | `vk_present.c` (`g_o.vsync`) | the swapchain's present mode is chosen at its creation: a change means recreating it |

Not live without a new start: `vk-device` and `vk-validation` (the device and the instance), `vk-unwritten-inputs`
(programs already compiled), `vk-pools-lazy` (pools already imported), `hid-batch` (a change between a batch's start
and its end would leave the shared memory's batch open), `audio-output` (the sink is opened for its layout),
`language` (the game reads it once), the players, the keyboard and its keys, `face-buttons`, `button-glyphs` and
`hd-rumble` (made into devices, fonts and the vibration library at the start).
