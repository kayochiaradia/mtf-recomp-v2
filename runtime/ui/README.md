# runtime/ui

(Plan 7, stages M2 and M3.) The settings menu over the game: F1, or Plus and Minus together on a controller; and
the performance monitor (F10). The top layer of the runtime: it includes `core` (the settings, log, platform, the
frame ring), `input` (the controllers' hold, the keyboard map) and the interfaces of `gfx/backend/gfx_overlay.h`,
`gfx_perf.h` and `gfx_upscale.h`, never Vulkan. Reference: `docs/dev/reference/ui.md`, `docs/dev/reference/perf-monitor.md`.

| File | Contents |
|---|---|
| `ui_draw.c/.h` | The draw list: virtual 1920 x 1080 units to window pixels; rectangles, gradients, soft-edged convex shapes, outlines and shadows, lines, glyph and image quads, clip rectangles |
| `ui_font.c/.h` | The glyph atlas: the project's font set rasterised with stb_truetype on demand, the menu's own faces, the fallback order by language, bold, button icons |
| `ui_text.c/.h` | UTF-8 text on the list: styles (size, weight, letter spacing, upper case), measuring, wrapping, a line fitted into a width with an ellipsis |
| `ui_theme.h` | The menu's colours, lengths and text sizes; the performance monitor's (`UI_PERF_*`) |
| `ui_frame.c/.h` | Where the menu's parts go in the window: banner, card, help card, hint bar; the menu size, the margin |
| `ui_motion.c/.h` | A value that moves to its place in 0.18 s |
| `ui_image.c/.h` | The image sheet: the project's logo (`tools/brand/make_icon.py`) |
| `ui_strings.c/.h` | The menu's texts by key in its language (`assets/strings`, compiled in) |
| `ui_menu.c/.h` | The model: tabs, pages and links, items, sections that close, focus, scroll, the open list of a row's values, session order, the two questions, actions on the settings |
| `ui_pages.c/.h` | The pages the menu fills itself: the keyboard's keys, amiibo, About |
| `ui_hd.c/.h` | The HD rumble page: RenHDrum's options laid out as its guide asks (the controller in use, the other controllers and the advanced rows behind a switch each, the test, the reset, the status and credit), from input's `pad_hd_page.h` |
| `ui_upscale.c/.h` | The Graphics tab's upscaling rows beyond the table: each engine's status line under the Upscaler, each Upscaler quality's size, Native's name per engine (`ui.md#the-upscaling-rows`), through `gfx/backend/gfx_upscale.h` |
| `ui_view.c/.h` | The menu's drawing: the banner with the tabs, the hint bar; the view while the game is prepared |
| `ui_view_parts.h` | What the four `ui_view*.c` files share |
| `ui_view_list.c` | The page's list in its card, the scroll bar, the open list of values |
| `ui_view_rows.c` | The rows: each kind of setting with its control, and the rows of the pages the menu fills itself |
| `ui_view_help.c` | The help card and the two questions |
| `ui_applet.c/.h` | The controller applet's screen: its view (`sdk/services/applet_controller.h`) drawn over the whole window, the players' cards, the prompts, the strap guide |
| `ui_input.c/.h` | Keyboard, mouse and controllers to the model's actions; repeat; which device's prompts |
| `ui_main.c/.h` | The menu's thread, what opens it, the game's focus, the controllers' hold, F11, restart now; the performance monitor's schedule, the controller applet's screen, F10 and its settings' appliers |
| `ui_raster.c/.h` | The CPU rasteriser of overlay lists (the golden test, the docs' pictures) |
| `ui_render.c/.h` | The golden scene and `--ui-render=DIR` (every page and both applet screens as PNG) |
| `ui_perf.c/.h` | The performance monitor's view, Longshot's FPS counter's layout: a `UiPerfStats` drawn for a level and corner, or its head over the open menu |
| `ui_perf_model.c/.h` | Its model: the source interface (`UiPerfSource`), the rate, the frame time and 1% low, the graph's columns and scale, the Dev lines |
| `ui_perf_source.c/.h` | The run's source: the frame ring, `gfx_perf`, the GPU memory account, the PC's RAM and CPU through the platform |
| `ui_perf_render.c/.h` | Its fixed numbers, a court of plain shapes, its golden picture and docs pictures |
| `ui_stb.c` | stb_truetype's and stb_image's implementations (third-party code, built with its warnings off) |
