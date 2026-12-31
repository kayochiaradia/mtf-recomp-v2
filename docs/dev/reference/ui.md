# The settings menu over the game (runtime/ui)

## What it is

(Plan 7, stages M2 and M3.) The player's settings menu, drawn over the running game: F1 on the keyboard, or Plus and
Minus together on a controller, opens it. It shows the settings table's rows (`settings.md`) in tabs, changes them
through the menu's interface (`cfg_menu.h`), and says which changes apply at once and which wait for a restart, which
it offers. It is a layer of its own, `runtime/ui`, at the top of the dependency order (`ARCHITECTURE.md`): it reads
the settings, the controllers and the window, and draws through a small overlay interface that a graphics back end
implements; nothing below it knows the menu.

![The Display tab](../../images/menu-display.png)

The tabs, in order: Display (the window, V-Sync, the mouse pointer and the screen's sleep, the graphics card),
Graphics (how the game draws its picture: scene scale, resolution, anti-aliasing), Sound, Controls, Game (the
console's language and mode, amiibo), Interface (this menu, the performance monitor, About) and Advanced (plano-23
stage 1; the rule for its rows: `settings.md#the-advanced-tab`).

The pictures on this page are drawn by the CPU rasteriser of this layer (`#the-cpu-rasteriser`) over a plain
gradient, not over the game: they hold nothing of the game's.

## How it works

### The overlay interface

`runtime/gfx/backend/gfx_overlay.h`. A list of triangles in window pixels (`OvVertex`: position, texture coordinates,
an sRGB colour with straight alpha), index runs with a clip rectangle and a texture each (`OvCmd`), and two textures:
the glyph atlas (one channel, coverage) and the image sheet (RGBA). A texture is written in bands of 16 rows with a
version per band; a reader copies only the bands newer than what it has, and pixels once written never change until
the texture's epoch changes. `GfxOverlay` is the Strategy: `show(list)` (copies what it needs and returns at once;
`NULL` hides), `target(w, h)` (the window's size now) and `stats`. `gfx_null_overlay` ignores every list; the
composition root (`app/main.c`) sets Vulkan's when the run has a window.

The hand-over is `OvMailbox`, three copies of a list: the producer copies into its own copy and swaps it with the
middle one (one atomic exchange); the consumer takes the middle one when it is marked fresh. Neither side waits, and
a copy's arrays only grow, so a steady menu allocates nothing.

### The Vulkan overlay

If the vertex, index or staging buffer cannot grow, skip the overlay before starting its rendering
or acknowledging texture rows. The frame keeps its incoming layout and the next presentation can
retry. This covers temporary buffer pressure. The initial textures still require device memory.

`runtime/gfx/vk/vk_overlay.c`, recorded by the present thread (`vk_present.c` `show`) after the game's picture is
blitted into the swapchain image and before the image goes to the display: dynamic rendering onto that image (loaded,
not cleared), one pipeline with alpha blending, two textures (the atlas as R8, the sheet as RGBA8, sampled
bilinearly), a host-visible vertex and index buffer. The shaders are 345 and some words of SPIR-V embedded in the file
(their GLSL is beside them). Everything is made on first use; the present thread waits for its own submission before
the next picture, so nothing the overlay owns is in use when it changes it. Within one picture the texture rows are
uploaded before the placeholders are cleared: an upload that brings a texture's real size destroys its placeholder, and
a command buffer must not name an image destroyed before it is submitted (`symptoms.md`). Plain Vulkan 1.3: no
extension, no vendor path.

The cost of a closed menu: one atomic load per picture shown (`vk_overlay_visible`), counted as "present-path
checks". While the menu is open (or the performance monitor shows) and the game's next picture is overdue, half a
period past when it was due (the game paused, or slow), the present thread shows the last picture again with the
newest list over it, then every period (counted as "pictures shown again under the overlay";
`vk-present.md#the-frame`).

### The draw list

`ui_draw.c/.h`. The menu draws in virtual units, a 1920 x 1080 screen scaled to fit the window and centred (the menu
size setting multiplies the scale: Small 0.867, Medium 1, Large 1.333). Rectangles (solid, horizontal and vertical
gradients, edges snapped to whole pixels), soft-edged convex shapes (rounded rectangles, each corner with its own
radius or all with one, their outlines inside the edge, circles, ellipses; the soft edge one pixel wide, or wider for a
glow or a shadow), lines, glyph and image quads, and a clip rectangle. Solid shapes sample the
atlas's white corner, so one pipeline draws everything. The arrays are kept between frames (`allocs` counts their
growths).

### Text

`ui_font.c/.h`, `ui_text.c/.h`. The project's font set (`build/fonts`, made by `tools/fonts/build_fonts.py` in every
build, `fonts.md`): below U+2E80 the standard font (Latin, Greek, Cyrillic) first; for a CJK character the font the
menu's language prefers first (`ui_fonts_prefer` with the language's `face`, `settings.md#languages`: the standard
font's Japanese, Chinese simplified, Chinese traditional or Korean), then the others; a font is read when first
needed, so a Korean or Chinese font is loaded only when a text has its characters. The button font for controller
icons and key caps. stb_truetype rasterises a
glyph the first time it is drawn at a size (in window pixels, so text is sharp at any window size) into a 2048 x 2048
coverage atlas; bold is the regular outline drawn thicker. A full atlas starts again (counted: "atlas restarts").
`ui_text.c` lays UTF-8 on a baseline with a style (font, size, weight, letter spacing, upper case), measures it,
wraps paragraphs, and fits a line into a width (`ui_text_fit`: at the left, the centre or the right; too long, it is
cut at a character and ends with an ellipsis). The menu is set in its own faces (`fonts.md#the-menus-faces`), the
performance monitor in the standard font. A line breaks at a space, or between two CJK characters (Han, kana, CJK symbols and full-width
forms), with the line-start and line-end rules of Japanese typesetting (kinsoku shori, JIS X 4051) and Unicode's line
breaking (UAX #14) that the texts need: never before a closing bracket or quote, a stop, comma, colon, question or
exclamation mark, the middle dot, an iteration mark, a small kana, the prolonged sound mark `ー` or the wave dash, and
never after an opening bracket or quote, so `お。` moves down together and `「` goes down with what follows it. A
Latin word inside CJK text stays whole, with the mark after it. Hangul is a letter: Korean is written with spaces
between words and wraps at them, as Korean games and the system do. A no-break space (French `130 %`) never breaks.

### Theme

`ui_theme.h`: the colours, lengths and text sizes as named constants in virtual units; the drawing files read only
these. They are Longshot's menu's measures and default theme, read as facts (`docs/research/longshot-menu-style.md`),
with five colours of our logo in the ribbon. No line of Longshot's code, no font and no picture of it is here.

### The frame

`ui_frame.c/.h` places the menu's parts from the window alone, in virtual units (pixels at 1080 lines and the medium
size); the performance monitor takes its margin and the banner's height from the same functions.

- The margin is 2.5 % of the window's height, 5 % at the large size.
- The banner is the whole width and as high as the larger of 70.2 and the margin plus 48.6.
- The hint bar is 48 high at the bottom. It is there with the keyboard or a controller and slides out with the mouse;
  the cards take its room.
- The page's card starts 24 from the window's left edge and 24 under the banner, and ends 24 over the bar. It is 40 % of
  the window's width, at least 640 units and at most 60 %.
- The help card is 16 to its right, up to 720 wide, its bottom level with the card's. It is as high as its text, up to
  the card's own height (Longshot's stops at 40 % of the window: ours grows instead of cutting a long help).

In the languages whose words are long (German, both Spanish, French, Italian, Dutch, Polish, Portuguese, Russian) the
tabs and the page's texts are 0.9 of their size (`ui_frame_text`).

### Motion

`ui_motion.c/.h`: a value that goes to its place in 0.18 s, eased out, from where it is when it is sent elsewhere. The
hint bar, the help card's height and a section's arrow move with it. A clock of 0 puts everything in place at once (the
self-tests and `--ui-render`).

### Logo and icon

`tools/brand/make_icon.py` (ported from the first project's, `THIRD_PARTY_NOTICES.md`) draws the project's icon, a
tennis ball with a fever trail, from shapes and gradients: nothing of Nintendo's art. Every build runs it into
`build/brand` when it is newer than its outputs: `mtf-recomp.ico` (16 to 256 px), the resource script that puts it in
the Windows executable as icon 1 (compiled with the toolchain's `llvm-windres`), the logo as PNGs, and `logo_rgba.h`
(the logo at 128, 96 and 48 px for the menu's header, `ui_image.c`). The window takes the executable's icon
(`plat_win32_window.c`). Without Pillow or NumPy the build says so once and the program has no icon and the menu no
logo.

### Texts

`ui_strings.c/.h`. Every word the menu shows is a text key: the table's (`setting.<key>.label`, `.help`, choices)
and the menu's own (`ui.*`), in `assets/strings/<language>.json`, compiled into the program by
`tools/settings/strings_c.py`. The languages are those of `assets/strings/languages.tsv` (`settings.md#languages`):
English, Brazilian Portuguese, Latin American and European Spanish, French, German, Italian, Dutch, Polish, Russian,
Japanese, Korean, Simplified and Traditional Chinese. A key missing in the menu's language is shown in English. The
menu's language is the `menu-language` setting: `auto` follows the console's language (`language`, `services.md`) to
the language the list gives it, else English; the setting's applier also sets the font the language prefers. A module's refusal comes
with a code in brackets (`[controller-taken] ...`); the menu shows its own text for the code (`ui.refused.<code>`).

### The menu

`ui_menu.c/.h`: the model, without drawing or devices. The tabs are the table's pages that have rows to show; a link
row opens its page over the tab (up to 4 deep); the items of a page are its sections and rows (and, for the pages the
menu fills itself, `#the-pages`). Actions: move, change a value (left / right step it; select turns a toggle, opens a
link, or lists a choice's values: up and down move in the list, select takes one, back leaves it as it was), back, close, the row's default, restore the tab, change tab, click, scroll. A change goes through
`cfg_menu_set`: a live row is applied at once by its module's applier, a restart row is saved and waits; a refused
change shows the module's reason in the help card. A section's title takes the focus too: select closes the section or
opens it, left closes it, right opens it; a closed section stays closed until the program ends (`closed`, by the
section's id). A title with nothing of its own under it has no arrow and takes no focus. A page opens with its first row focused, not a title. The focus stays on its item when rows above it
come or go. A preset row (`settings.md#presets`) steps through its levels like a
choice (Custom among them only while it is the value) and its default action restores the rows under it.

Two questions: Restore tab (Cancel focused first; Restore puts the tab's rows, and its links' pages, back to their
defaults) and, on closing with a change waiting for a restart, Restart now / Later. Restart now starts the
program again with the same command line (`plat_process_start`) and ends this run; Later closes and the help card keeps
saying a restart is pending.

### The pages

`ui_pages.c/.h`, the pages the menu fills itself: the keyboard's keys (one row per button, from `keyboard-map`;
select, then press the key: Esc cancels), a gamepad's buttons (one row per button of the game, from `gamepad-map`;
select, then press the pad's button: the two trade places, at once; Esc cancels, `input.md#a-players-own-layout`), amiibo (the files of the amiibo folder: select holds one to the reader,
again takes it away, `nfc.md`) and About (the version and build, the GPU and its driver, the save folder, the settings
file, the licences: `THIRD_PARTY_NOTICES.md`).

![Players](../../images/menu-players.png)

### The HD rumble page

(plano-14 V5.) `ui_hd.c/.h`, opened by Controls > Vibration > HD rumble settings (shown while Vibration and HD rumble
are on and RenHDrum's library is up). It shows RenHDrum's own options as input offers them
(`input.md#hd-rumbles-page`), laid out as RenHDrum's `docs/integration/ui-guidelines.md` asks (read at 0.7.2), in the menu's
own theme:

1. **Now**: the bridge's status line, in the menu's language (its fixed sentences have our texts; a load error shows
   as RenHDrum says it). Then **Test vibration**: RenHDrum's tap on the left, then on the right, of player 1's
   controller.
2. **In use: DualSense (USB)**, or "Connect a controller as player 1 to see its settings": the basic rows of the
   family of the controller RenHDrum plays (with several, the lowest-numbered player's), those of its link only (a Bluetooth-only row is hidden while it is wired).
3. **Other controllers** (Hidden / Shown): the other families' cards, to set them before connecting one.
4. **Advanced settings** (Hidden / Shown): the advanced rows of the family in use (with Intensity and Lift weak
   rumble, which every family shares), then **Reset to recommended**, whose value says Recommended or Custom.
5. The credit line, **Powered by RenHDrum 0.9.1** (the version the library reports).

The page's own rows (3, 4, the reset and the credit) belong to no card: a card closed by its title hides its options only,
and a card without options has nothing to close.

A row that has no effect at the chosen value of a row it depends on, directly or through another, is hidden
(RenHDrum's `requires`: the DualSense's Strength while its rumble is Standard, Trigger strength, its sensitivity and the
speaker's volume while HD Haptics+ is off). HD Haptics+ is off by default here (`input.md#hd-rumbles-page`). A row's text
is ours by RenHDrum's key (`ui.hd.opt.<key>`, in every language of the menu); a row a newer RenHDrum adds shows its own
English text until we write ours. Every change applies at once (on the gamepads thread's next round) and is kept in
`renhdrum.ini`; X puts a row back to its recommended value.

### The upscaling rows

**Graphics > Anti-aliasing and upscaling** places the method and its controls between resolution and scene effects.
The menu reads the selected adapter through `gfx_upscale()` and the capability hooks in
[the Vulkan back end](vk-backend.md#the-upscaler-row). Opening the menu never waits for an SDK.

| Method | Controls |
|---|---|
| Game original | 3D scene resolution, FXAA and SMAA. Scene-only SMAA appears with a nonzero level. |
| Off | 3D scene resolution. The stored FXAA and SMAA choices are inactive. |
| Automatic | Mode, using the selected manufacturer's ready engine |
| NVIDIA DLSS / DLAA | Mode and DLSS model |
| AMD FSR | Mode and FSR sharpening |
| Intel XeSS | Mode |

The help card lists status only for methods offered on this machine. It distinguishes readiness, waiting for a
recognised scene and actual drawing. The current session supplies that status even when the selection is pending
a restart. The menu projects a missing preference to Game original without rewriting the file. See
[values a PC may lack](settings.md#values-a-pc-may-lack). The focus follows row identity when the scale control
above Method appears or disappears.

Mode reports the 3D resolution for the selected pair of method and output, including an output staged for next
start. The SDK answer is cached per mode and output. The menu falls back to these estimates when a query has
no result. The performance overlay reads actual input and output dimensions separately.

| Mode | DLSS | FSR | XeSS |
|---|---|---|---|
| Native | DLAA, 1 | FSR Native AA, 1 | XeSS Native AA, 1 |
| Quality | 1 / 1.5 | 1 / 1.5 | 1 / 1.7 |
| Balanced | 0.58 | 1 / 1.7 | 1 / 2 |
| Performance | 1 / 2 | 1 / 2 | 1 / 2.3 |
| Ultra performance | 1 / 3 | 1 / 3 | 1 / 3 |

The CPU renderer illustrates each native mode and Off in a separate in-memory store. These examples contain
no game art, settings from the installation or live hardware information. `ui-upscale` tests the choices and
help lines on synthetic adapters. `ui-appliers` saves and reloads the two stock filters across five starts.

### The view

Drawn over the game without a shade: what is behind the cards stays visible. `ui_view.c/.h` draws the banner (the
ribbon, the logo, the program's name, the tabs in the middle with the keys that change them, the version at the right),
the hint bar, and the view shown while the game is being prepared. When the tabs do not fit, their padding shrinks
first, then the program's name goes, then the version. The rest is in three files, which share `ui_view_parts.h`:

- `ui_view_list.c`: the page's list in the card. A page a link opened has its name and a Back arrow at the top. Sections
  with their titles, the rows, the scroll bar, and the open list of a choice's values over the card.
- `ui_view_rows.c`: a row for each kind of setting. A choice stands between two arrows, a slider has its track and its
  value, a toggle is a check box, a link has an arrow. The control has 55 % of the row (at least 280 units); in a row
  that only holds a text (a key, an amiibo) the name has all the room the text leaves. A row under a preset is indented
  by `UI_UNDER_INDENT`. The facts of About wrap onto as many lines as they need.
- `ui_view_help.c`: the help card (the row's whole name, its help, its value whole when the row cut it, the chosen
  value's help, the default, what set the value when it was not the player, "Takes effect after a restart"; a refusal's
  reason) and the two questions, which take the page's place in the card.

The focused row is filled and outlined. With the mouse the row under it has a faint outline and the hint bar is hidden.
The view notes where it drew what the mouse can point at (`UiHit`); a part scrolled out of the card is not noted.

A name or a value longer than its place ends with an ellipsis and the help card shows it whole. `ui-menu-fit` counts
those texts in every language (below).

![The list of a choice's values](../../images/menu-list.png)

![With the mouse: no hint bar](../../images/menu-pointer.png)

### Session order

Controls > Players starts with the four live assignments, followed by the existing saved rows. The menu
reads [the current order](input.md#session-order) every frame. An activity ring identifies the device even
when names match. Select once for the source, then select a destination. Back cancels the pending move.
Only the four live rows take focus during this operation. A changed generation cancels it. The offline
`--ui-render` preview uses four sample names. The runtime always uses the actual assignments.

### Input

`ui_input.c/.h` turns the devices into the model's actions each frame:

| | Keyboard | Controller (the Switch's buttons) | Mouse |
|---|---|---|---|
| Open, close | F1, Esc (on the first level) | Plus and Minus together | |
| Move | arrows | d-pad, left stick past half | point |
| Change | left, right | left, right | click a value's arrows, drag a slider |
| Select (nothing on a slider) | Enter, Space | A | click (on a choice: its list of values) |
| Close or open a section | Enter, left, right on its title | A, left, right | click its title |
| Back | Esc | B | right button |
| Row to default | Backspace | X | |
| Restore tab | R | Y | |
| Tabs | Q, E, Tab, Shift+Tab | L, R, ZL, ZR | click a tab |
| Scroll | | | wheel |

The keyboard's own controller (the keys that play as one) is left out of the controller column but for the directions:
the menu reads the keys themselves, and a key that is also a button would act twice.
A held direction repeats after 380 ms, every 90 ms. The hint bar follows the device used last: hidden for the mouse,
key caps for the keyboard, the controller family's icons for a controller (`pl_buttons_family_of`, `face-buttons`).

#### The menu's hold

While the menu is open the game gets no controller input: `ui_main.c` installs input's filter
(`input.md#the-menus-hold`), which reads each controller's sample for the menu and keeps it from the game. A
controller holding a button or a navigation direction at close stays held until neutral, so the B that closed the menu
does not reach the game. The keyboard is read from the window's key state, which the game's keyboard controller also
reads; it is held the same way (it is one of input's devices).

The filter consumes Plus and Minus together while the UI wakes. Both buttons must be on the same device to open or close the menu. A disconnect clears that slot's
directions, buttons, shortcut history and release guard. Closing the menu publishes its release
guard and closed state while holding the same lock as the sample callback.

### The menu's thread

`ui_main.c/.h`. The menu's thread waits on a condition while the menu is closed: nothing of the menu runs per frame.
F1 (the window's key observer) and Plus with Minus (input's filter, on hid's thread) wake it.
While open it reads the devices, acts, draws the menu into a draw list and hands a copy to the overlay about 60 times
a second, never waiting for the picture. F11 (also through the key observer) changes the full-screen setting. The
same thread draws the performance monitor on the same list, alone while the menu is closed and as one line over it
while it is open; F10 steps through its modes (`perf-monitor.md#how-it-works`).
The controller applet's screen is drawn by the same thread (the overlay has one producer): the applet wakes it at each
change of its view, and while the applet is in front it draws about 60 times a second, the menu over it when both are
up ([The controller applet](#the-controller-applet)).

### Pause

On the console HOME takes the game out of focus. Opening the menu does what the console's applet manager tells an
application whose focus changes: `applet_focus_menu(1)` queues AppletOE message 15 (FocusStateChanged) and
`GetCurrentFocusState` then answers 3 (Background); closing queues it again with the focus underneath: 1 (InFocus), or
2 while the controller applet is in front (`services.md#library-applets`). A LAN request or a connected Local Play room
(`services_net_session_active`) opens the menu without that message so that the other players can continue. What the console does for this game:
[What the console does](#what-the-console-does); what the game does with the message (it stops its match and draws
black until the focus comes back, measured): [How to test it](#how-to-test-it). Out of focus the game's steps run at
60 whatever `frame-rate-cap` asks (`step_rate_focus`, `frame-pipeline.md#the-match-signal`): it still runs its match
step behind the menu.

### The controller applet

`ui_applet.c/.h` draws the controller applet's view (`applet_controller.h`; what it decides and answers:
`services.md#the-controller-applet`) over the whole window, opaque, as the console's applet covers the game:

The selection screen follows the light panel and dark header and footer of [Nintendo's Switch 2 controller
selection screen](https://en-americas-support.nintendo.com/app/answers/detail/a_id/22416). The header shows how
many players the game needs. Each requested player has a numbered slot. A connected slot shows the controller's
name and icon. Identification colours and per-player messages come from the game when provided.

The instruction describes the PC's single-button join. The confirmation prompt beneath the slots becomes active
when the game has enough players. The footer shows Cancel. Both prompts use player 1's controller family, face
button layout or mapped keyboard keys. All graphics and glyphs are drawn by the runtime.

The strap guide (mode 1) shows our own words on Joy-Con straps and A or B Close, in the settings menu's look (its
banner, a card, its hint bar), as an error's code and a notice of ours do. The view's pictures are drawn by
`--ui-render` like the menu's pages:

![A single player reconnecting a controller](../../images/applet-reconnect.png)

![The controller applet: 2 of up to 4 players in](../../images/applet-controllers.png)

The applet reads the controllers itself (`npad_players_now`), not the menu's input: while the menu is open over it the
menu's hold keeps the buttons from both, and the B that closes the menu is held until let go.

### The CPU rasteriser

`ui_raster.c/.h` draws an overlay list into an RGB picture as the Vulkan overlay does (pixel centres at +0.5, the
top-left fill rule, colours and texture coordinates interpolated, bilinear sampling clamped to the edge, the same
blend), within rounding. `ui_render.c/.h` uses it for:

- the golden picture: a fixed scene of every kind of shape, the logo at two sizes, text in Latin with accents,
  Cyrillic and Greek, Japanese, Chinese and Korean, upper-case tracked text, a clipped line, controller icons, a key
  cap and a wrapped paragraph, 960 x 540 (`docs/images/ui-golden.png`);
- `mtf-recomp --ui-render=DIR`: each page of the menu and both questions at 1920 x 1080, in English, over a gradient.
  `tools/ui/render_pages.py` runs it and writes the compressed copies in `docs/images` (1280 x 720); `--golden` also
  replaces the golden picture (only for a deliberate change of the drawing: look at it first).

![The golden picture](../../images/ui-golden.png)

## What the console does

HOME opens the system's HOME menu over the game. What the game is told depends on the focus handling it asked for at
its start: this game calls `ISelfController::SetFocusHandlingMode(0, 0, 1)` and `SetOutOfFocusSuspendingEnabled(0)`
(logged at every start: "focus handling mode set: 0 0 1", "out-of-focus suspending set: 0"). In libnx's reading of
these flags that is `AppletFocusHandlingMode_SuspendHomeSleep`: the system suspends the game while HOME's menu or
sleep has it out of focus, and the game is not asked to pause itself (not measured on a console). The settings of
the system (language, controllers, vibration) are changed in the system's settings, outside the game; a language
change restarts the game.

## What we do the same and where we differ

- Same: the menu opens over a game that keeps its state; the controllers are held from the game while it is open;
  the language and the other restart rows take effect at the next start, as the console's do.
- Different: the console suspends this game while HOME's menu is shown (the focus handling it asked for); here the
  game keeps running and is told it lost the focus (message 15, focus 3), which is what the console tells a game that
  asked to be told. The game answers it by itself: it draws black pictures while out of focus and its match stands
  still until the focus comes back (measured: [How to test it](#how-to-test-it)). We do not stop the game's threads
  (the brief: no freeze of our own invention).
- The menu is ours, over the game, in the game's window: the console has no such menu. It changes the PC's settings
  (graphics, sound, controllers, the program's own) and the few system settings the game reads (language, vibration).

## Options

| Option | Default | Meaning |
|---|---|---|
| `menu-language` | `auto` | the menu's language: `auto` (the language `settings.md#languages` gives the console's, else English) or a code of that list (`en`, `pt-BR`, `es-419`, `es-ES`, `fr`, `de`, `it`, `nl`, `pl`, `ru`, `ja`, `ko`, `zh-Hans`, `zh-Hant`); live |
| `menu-size` | `medium` | `small`, `medium`, `large`: the menu's scale over the window (0.867, 1, 1.333), the performance monitor's and the controller applet's with it; live |
| `fullscreen` | `0` | borderless over the window's monitor (F11); live (`vk-present.md#full-screen`) |
| `--ui-render=DIR` | | draws every page into DIR as PNG and exits (no game files needed): in English, or in the language `menu-language` names when it is not `auto` (`--ui-render=DIR --menu-language=ja`, to look at a translation without the game; the performance monitor's pictures stay English) |

The settings the menu shows, and which are live, are `docs/user/settings.md`.

## How to test it

Self-tests (`runtime/tests/test_ui.c`, no game, no GPU):

- `ui-golden`: the golden scene drawn now against `docs/images/ui-golden.png`: at most 0.2% of the pixels may differ
  by more than 24 in a channel, and the mean difference must stay under 0.6 (another compiler's or CPU's rounding
  moves an edge pixel, never the picture). Needs the font set (`build/fonts`: every build makes it).
- `ui-frame`: the banner, the cards and the bar in 1280 x 720, 1280 x 800, 1920 x 1080, 2560 x 1080, 2560 x 1440 and
  3440 x 1440 at the three sizes, the bar shown, hidden and half way: inside the window, none over another, the rows
  inside the card, the two cards' bottoms level; and the heights and widths in pixels at the medium size.
- `ui-look`: what the view gives the mouse on a page, with a list open (only its lines and what closes it) and in a
  question; the hint bar going when the mouse is used; how a motion starts, turns back and ends.
- `ui-menu`: the model on the run's table: the first tab (Display) and its first row, a toggle changed and put back
  to its default, a live row with nothing waiting, Restore tab (Cancel first, then Restore), the tabs in order, a
  restart row on another tab, Close asking Restart now / Later, tabs wrapping to Advanced (its first row Picture
  timing), a link opening its page, a section closed and opened, a choice's list opened, left and taken from, a module's refusal shown with the menu's own text, Restart now.
- `ui-menu-fit`: every tab drawn (the view's draw list, `ui_text_record`: each line and icon with the clip it was drawn
  under) in every language of `assets/strings/languages.tsv`, at the three menu sizes, in windows of 1280 x 720, 1280 x 800,
  1920 x 1080, 2560 x 1440 and 3840 x 2160; each row focused with each of its values (a toggle's two, a choice's own,
  a slider's ends, a preset's levels), and a choice's list opened; every capability answered yes and a row's
  visibility rules met first. The pages a link opens too: the players' rows the same way, the keys, the amiibo list
  and About item by item, and HD rumble's page over a fake table of every option our strings name (each value, the
  other controllers' and the advanced settings shown); and the Upscaler's help with every state and reason of each
  engine, each engine in turn this run's (a refusal then adds the fallback sentence), over a fake upscaling back end
  (`gfx_upscale_set`). No line or icon may run out of its clip or of the window, and no help may be higher than its card
  can be (`ui_view_help_room`). A name or a value cut with an ellipsis is counted: the log gives the number of different
  texts for each language at the medium and the large size at 1920 x 1080 and lists the medium ones, and more than
  `FIT_CUTS` at the medium size fails. On 2026-12-30, medium: none in English, Portuguese, both Spanish, German, Italian,
  Korean and both Chinese; Dutch 2, Polish 3, French 4, Japanese 6, Russian 12. Large: 6 (Chinese) to 40 (Russian). Lists
  the PC fills (graphics cards, controllers) are not drawn there.
- `ui-glyphs`: every character of every language's texts, and its capital, found in a font of the set with the menu
  in that language, a CJK one in the language's own first font (`settings.md#languages`); first that the check itself
  tells a missing code point, Hangul outside the standard font and a simplified-only character outside the
  traditional font; the menu's own face draws the Latin letters, accented ones too, in every language but Russian.
- `ui-wrap`: where `ui_text_lines` breaks (the breaks `ui_text_wrap` draws): Latin at spaces; Japanese with `。`, `」`,
  small kana and `ー` never starting a line and `「` never ending one; a Latin word with its stop kept whole inside
  Chinese; Korean at the spaces between words. Each width is measured from the text, so the fonts' advances do not
  decide the result.
- `ui-upscale`: the upscaling rows over a fake back end (`gfx_upscale_set`): the Upscaler's status lines in each state
  and each refusal's reason, the chosen engine's fallback sentence, a shown value that is not the run's (not called
  chosen), in English and Brazilian Portuguese (every language's status lines fit: `ui-menu-fit`); Native's help per
  engine; each Quality's size from the documented shares (1920 x 1080 from `output-lines`, 2560 x 1440 without), then
  from the engine's answer.
- `ui-text-breaks`: a line break in a wrapped text starts a line after a word as after a space, two leave an empty
  line, one at the start gives an empty first line.
- `ui-menu-preset`: a preset row on a made-up table (`settings.md#presets`): right and left step through its levels and
  wrap, a row under it changed alone makes it Custom (its text and help), right from Custom goes to the first level, X
  restores its rows, its default text is the level of every default; drawn at 1920x1080, the rows under it start
  `UI_UNDER_INDENT` further in than its label.
- `ui-hd-page`: the HD rumble page over a fake RenHDrum table (no DLL), no controller in use: its items and which
  take the focus, the status line in our words, the credit with the version; HD Haptics+ offered, off, the rows under
  it hidden; Other controllers shown (the DualSense's
  haptics switch and a future row in the core's English); Haptics switched off through
  the page's queue (Strength hidden) and put back with X; the advanced rows and the reset (Custom, then
  Recommended); the texts in Brazilian Portuguese.
- `ui-pad-buttons`: the gamepad's buttons page: a button chosen by pressing it, a cancel, Default.
- `ui-input`: each key, button and click to its action; a held direction's repeat; Plus with Minus closing; the
  prompts following the controller used; the key question taking the next key; the mouse on an open list and through the
  list's mapping.
- `ui-applet-screen`: the controller applet's screen as `--ui-render` draws it: opaque over the backdrop (a corner
  darker than any backdrop pixel), each of the four cards topped with the game's colour for its player; the strap guide
  has no cards.
- `ui-mailbox`: the producer's newest list taken once, a hidden list, no allocation for a steady list; the null
  overlay.
- `ui-appliers`: each live row set through the menu's interface reaches its module (the present mode and the swapchain remade,
  full screen, the window size and a drag's save (`window.md#the-size`), the four Vulkan switches, the menu size), and
  restoring the defaults brings each back; `vk-translate` and `vk-validation` have no row.

Game runs: a pad script can open the menu (`PLUS+MINUS`), move, change a row and close it like a player, and press a
key (`KEY=F1`, `KEY=F11`: `input.md#pad-scripts`). The routes `docs/dev/game/routes/menu-*-vk.txt` drive the checks
of `docs/tested/settings.md`; pictures of the window are taken with `PrintWindow(PW_RENDERFULLCONTENT)` (a copy of
the screen gives whatever covers the window), the game's own frames with `--shots`. Measured on 2026-12-08 (the
details and the other rows: `docs/tested/settings.md`):

- Pause: the game takes message 15 at once (`ReceiveMessage`, then `GetCurrentFocusState` 3), draws black pictures
  while out of focus, and its match stands still: over a rally the menu was open 3.8 s and about 1 s of play passed
  (the game's few frames before it stops); over the introduction the introduction went on after closing.
- Closed: the menu's thread waits (0 lists while closed in every run); the present path checks one atomic per
  picture (R1: 10,394 checks, 663 pictures drawn over while open, 21 allocations in the whole run, none per frame).
  Open: about 60 lists a second; 176 to 439 glyphs rasterised once, no atlas restart.
- V-Sync off at once: FIFO to MAILBOX in 20 ms; the present thread's wait for the display slot from 7 to 15 ms a
  frame to 0.2 ms; still 60 frames a second (the game paces itself). F11: the swapchain at the monitor's 2560 x 1440
  in 30 ms, and back.
- The menu's language and size change at once (English, 1.25 times larger: the large size's factor then); Restore tab empties `settings.toml`;
  Restart now starts the same command line, whose run reads the new language.

## Known problems

- The Upscaler quality's size is of the whole picture: with 3D scene resolution at Game original in handheld mode the
  game draws its scene at three quarters of it, and the size shown does not say so.

- The game's reaction to message 15 is what the runs measured (`#how-to-test-it`), not what the console does for this
  game (`#what-the-console-does`).
- While the menu is open the game draws black (its own answer to focus 3, measured): the menu is over black, not over
  the game's picture as in the mock. The game's answer to focus 2 (the controller applet in front) is not measured:
  in the runs of 2026-12-10 the game asked for the applet from its main thread, which waits in the call until the
  applet ends; the applet's screen is opaque, so whatever the game draws meanwhile does not show.
- The 12 languages after English and Brazilian Portuguese were translated by a model (2026-12-11), not by native
  speakers; `assets/strings/glossary.md` lists the terms and the sentences a native speaker should review first. Their
  layout and glyphs are proved by the self-tests and `--ui-render`, not in the game.
- Some long names and values are cut in a row in Dutch, Polish, French, Japanese and Russian, and in every language at
  the large size ([How to test it](#how-to-test-it)); the help card shows them whole.
- The amiibo page lists the files; it has not been driven through a game that reads an amiibo (no route yet).
- The keyboard's key page changes `keyboard-map`, a restart row: the keys change at the next start.
- The HD rumble page with a controller in use was looked at once (R2, a DualSense by Bluetooth,
  `../../tested/README.md#vibration-and-renhdrum-plano-14-branch-controls-fix`); its options were not changed there.
- On Linux the window has no icon yet (the executable's resource is Windows only).

## Code files

`runtime/ui/`: `ui_draw.c/.h`, `ui_font.c/.h`, `ui_text.c/.h`, `ui_theme.h`, `ui_image.c/.h`, `ui_raster.c/.h`,
`ui_strings.c/.h`, `ui_menu.c/.h`, `ui_pages.c/.h`, `ui_hd.c/.h`, `ui_upscale.c/.h`, `ui_frame.c/.h`, `ui_motion.c/.h`,
`ui_view.c/.h`, `ui_view_parts.h`, `ui_view_list.c`, `ui_view_rows.c`, `ui_view_help.c`, `ui_applet.c/.h`, `ui_input.c/.h`,
`ui_main.c/.h`,
`ui_render.c/.h`, `ui_stb.c` (`runtime/ui/README.md`); `runtime/gfx/backend/gfx_overlay.c/.h`, `gfx_upscale.c/.h`;
`runtime/gfx/vk/vk_overlay.c`, `vk_live.c`; `runtime/tests/test_ui.c`; `tools/brand/make_icon.py`,
`tools/ui/render_pages.py`, `tools/settings/strings_c.py`; `assets/strings/`.
