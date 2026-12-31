# Controller routes

Pass a route to `--pad-script`. Each file gives elapsed seconds and the controller state to hold from that time.
The [boot measurements](../boot.md#routes) describe save prerequisites and the screens reached.

| File | Route |
|---|---|
| `adventure-story-vk.txt` | Enter Adventure and advance its introduction. |
| `controller-applet-cancel-vk.txt`, `controller-applet-close-vk.txt`, `controller-applet-confirm-vk.txt` | Exercise the three exits from controller selection during a match. |
| `doubles-serve-vk.txt` | Hold the first Academy hard-court doubles serve for a framing comparison. |
| `free-play-rules.txt` | Open the Free Play rules. |
| `main-menu.txt`, `main-menu-new-save.txt` | Reach the main menu with an existing or a new save. |
| `main-menu-vk.txt`, `main-menu-vk-validation.txt` | Reach the main menu with Vulkan, with timings for normal or validation runs. |
| `menu-advanced-vk.txt`, `menu-match-vk.txt` | Exercise the settings menu on the title screen and during a match. |
| `menu-look-vk.txt` | The settings menu alone, on the title screen: lists, sections, tabs, size, a question. |
| `menu-quality-vk.txt` | Toggle the four scene effects during practice and defer the shadow restart. |
| `menu-restart-vk.txt`, `menu-restore-vk.txt` | Exercise restart and restore actions in settings. |
| `perf-monitor-vk.txt` | Exercise the performance monitor. |
| `practice-vk.txt`, `practice-pause-vk.txt` | Reach the practice court and its pause prompt. |
| `realistic-swing-vk.txt` | Realistic mode: into a match and serve with a computed swing. |
| `split-screen-player-1-vk.txt`, `split-screen-player-2-vk.txt` | Two controllers in Free Play: a split-screen match, then its pause. |
| `local-play-host-vk.txt`, `local-play-guest-vk.txt` | Two copies on one PC make and join a Local Play room; the host wins the first point. |
| `tournament-vk.txt`, `tournament-serve-vk.txt` | Reach the first tournament match and play a serve. |

Except for `menu-look-vk.txt` (2026-12-30) and `menu-quality-vk.txt` (2026-12-17), the settings-menu routes (`menu-*-vk.txt`, `perf-monitor-vk.txt`) press the keys the menu took when each was built
(2026-12-08 and 12-09). Since then the menu changed: plano-23 stage 1 (2026-12-11) opens it on a new first tab, Display
(seven tabs: Display, Graphics, Sound, Controls, Game, Interface, Advanced), V-Sync follows Full screen and (stage 2,
out of full screen) Window size, and the Advanced tab starts with Picture timing and has no Missing shaders or Vulkan
validation row (the Shaders rows came before that). Adapt a route's steps to the menu of the day before running it
again; they were not run on the new menu. Since 2026-12-30 (plano-50) a section's title takes a DOWN of its own and A on a
choice opens its list of values (left and right still step it), which `menu-quality-vk.txt` does not know either.
