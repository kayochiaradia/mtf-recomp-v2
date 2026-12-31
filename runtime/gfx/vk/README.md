# Vulkan runtime

The module inventory and lock order are in [the graphics README](../README.md).

| File | Responsibility |
|---|---|
| `vk_program_index.c` | Checks the player's graphics program index and looks up FSHA pass roles by the complete set of stage keys. |
| `vk_pipe_lib.c` | Builds and links compatible Vulkan graphics pipeline libraries. Its table lock is released before entering the driver or the pipeline cache lock. |
| `vk_pool_reads.h` | Match a repeated buffer read to a mirror range already marked in the current job. |
| `vk_scene.c/.h` | Recognise the 3D scene and its camera. Apply projection jitter for a temporal consumer and identify camera cuts. |
| `vk_scale.c/.h` | Render the confirmed scene attachments at the provider’s input resolution. |
| `vk_tex_source.c` | Gather virtual texture pages and check eligible all-zero contents. |
| `vk_tex_index.c`, `vk_tex_index.h` | Find live image storage and overlapping byte ranges by GPU address under the texture lock. |
| `vk_post.c/.h` | Create scratch images and compute pipelines shared by spatial and temporal passes. |
| `vk_motion.c/.h` | Prioritise motion variants requested by draws and retain per-device hints. |
| `vk_objects.c/.h` | Match position banks and draw moving solids at equal depth with the previous frame's vertex data. |
| `vk_objects_store.c/.h` | Keep the previous frame's position banks in draw order (`docs/dev/reference/vk-backend.md#the-store-in-draw-order`). |
| `vk_hold.c/.h` | Who holds a job until the GPU ran it (`docs/dev/reference/vk-backend.md#held-jobs`). |
| `vk_pass_stats.c/.h` | `--vk-pass-stats`: draws, replay time and GPU time by kind of render pass. |
| `vk_court.c/.h` | Integrate subpixel coverage of recognised court markings in the geometry pass. |
| `vk_scene_gpu.c` | Prepare GPU inputs and evaluate a view before post-processing. |
| `vk_screen.c` | Construct single-colour graphics pipelines for the overlay and filtered copies. |
| `vk_blit.c` | Convert a 2D colour rectangle through its views on GPUs without a packed R11G11B10F blit destination. |
| `vk_feedback.c` | Copy a colour target for a draw that samples it (`docs/dev/reference/vk-backend.md#a-draw-that-reads-its-own-target`). |
| `vk_stencil_clear.c` | Clear the stencil bits of a mask and keep the others. |
| `vk_temporal.c/.h` | Record the replay thread's per-draw temporal census in the run log folder. |
| `vk_light.c/.h` | The light replay of steps without a picture: the rule applied to the replay's draws, clears and dispatches, and the run's counts (`docs/dev/reference/frame-pipeline.md#light-replay`). |
| `vk_light_census.c/.h` | The light replay's census, a diagnostic (`MTF_DIAG_LIGHT_LOG`): a row a step of its commands, what was left out and kept, the programs and textures named once (`docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture`). |
| `vk_light_rule.c/.h` | The light replay's rule, pure for the self-tests: which targets the game draws every step (the 16 steps before), which draws and clears of a step without a picture run, which textures a dispatch may read (`docs/dev/reference/frame-pipeline.md#the-16-step-window`). |
| `vk_position_inputs.c/.h` | Find all possible vertex Position sources through SSA, memory, calls and control flow. |
| `vk_position_module.c/.h` | Index the SPIR-V interface and resolve direct access-chain byte layouts. |
| `vk_position_exact.c` | Compute the comparison masks for a single provable path through the vertex shader. |
| `vk_spirv_prev.c/.h` | Rewrite a translated vertex module to emit a second clip position using caller-selected previous banks. |
| `vk_vendor_lib.c/.h` | Find a vendor's files together in the installed layout. |
| `vk_present_slot.c/.h` | The provider display grid (held phase, bound, misses), the newest-completed choice and the cost percentiles, on the host clock. |
| `vk_wsi_rule.c/.h` | How long an acquire waits for the display and how long a refused window is tried again, pure for the self-tests. |
| `vk_submit.c` | A queue submission, made again while the driver has no memory for it. |
| `vk_present_shot.c/.h` | Screenshots of what is shown: the frames chosen, the copy to the CPU and the PNG. |
| `vk_framegen.c/.h` | Make pictures between the game's last two by optical flow (`docs/dev/reference/vk-framegen.md`); its programs are in `framegen/`. |
| `vk_fg_fit.c/.h` | Whether the GPU has time for the pictures `framegen` = `auto` makes, pure for the self-tests. |
| `vk_fg_pace.c/.h` | How many pictures frame generation shows per game frame and when, pure for the self-tests. |
| `vk_latency.c/.h`, `vk_reflex.c`, `vk_anti_lag.c` | Driver latency providers (Reflex, Anti-Lag 2), submit and present ids; the interface is `base/latency.h` (`docs/dev/reference/latency.md`). |
| `vk_xess.c/.h` | Query Intel XeSS-SR requirements and input sizes. |
| `vk_xess_internal.h` | Specify the optional XeSS Vulkan call boundary. |
| `vk_xess_view.c` | Compute XeSS-SR or Native AA in a per-camera context. |
| `vk_ffx_storage.c` | Match Vulkan storage formats to the FSR 3.1.6 provider. |
| `vk_ffx.c/.h` | Bind the optional Windows FidelityFX loader and describe its Vulkan upscaling ABI. |
| `vk_neural.c/.h`, `vk_neural_ngx.c`, `neural/` | DLSS 5 over the upscaler's picture: settings, images and passes; the NGX parameters; the shader. |
| `vk_fsr.c/.h`, `vk_fsr_internal.h` | Negotiate the FidelityFX device session, query sizes and own its worker. |
| `vk_fsr_view.c` | Translate one camera's complete view into FidelityFX creation and dispatch descriptors. |

The device probe publishes through release/acquire state. Replay owns the camera queue and retired list, and allows one background camera creation at a time. A worker holds only copied context parameters. Its completion flag transfers the context back to replay. Shutdown joins workers before closing the DLLs or the device.

`vk_smaa.c` runs optional scene shading and spatial anti-aliasing before the HUD or SMAA on the composed picture, using `smaa/`.
