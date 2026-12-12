# 0017. Tcl/Tk for the setup window

Status: implemented for review. The owner reviews the screen renders before release.

## Question

The launcher uses a system message box. Setup needs a resizable wizard before a graphics driver or
game is available. The installer already carries CPython for the step runner.

## Options weighed

- egui/eframe, considered in decision 0014, needs a graphics context on its desktop paths. Shipping a
  software graphics stack increases the package and the driver combinations to check before setup starts.
- Slint has a software renderer. Its royalty-free desktop terms and GPL option would add a different
  licensing arrangement to the project's MIT-compatible dependency policy.
- Native Win32 controls plus a separate Linux implementation would require two sets of layouts and
  approval pictures. The launcher's message box has no step navigation, file drop or details pane.
- Tcl/Tk supplies keyboard-operable widgets, file dialogs and CPU drawing on Windows and X11. A Wayland
  desktop or Steam Deck uses XWayland. Native Wayland and screen reader coverage remain acceptance items.

## Choice

Use Tk 8.6.15 (Tcl/Tk permissive licence) with CPython's tkinter binding. The Rust application owns
the application state, window lifetime, button commands and background jobs. A private widget host
receives display data over pipes. Headless commands do not load Tk. Desktop packages need the Tk
libraries, scripts, tkinter and TkDND for file drops. The widget host requests the project's Noto-derived
MTFR font for the selected script and uses platform font fallback. Tab, Shift-Tab, Space and Enter
operate the controls. A visible focus indicator is required. Check CJK shaping and screen readers on
each release platform. [Tkinter architecture](https://docs.python.org/3/library/tkinter.html)
and [Tcl/Tk terms](https://www.tcl-lang.org/software/tcltk/license.html).

## What was measured

Windows x64, CPython 3.13.15, Tk 8.6.15, 2026-12-11, source baseline ec51188.
On disk the two core DLLs, their two script directories and the tkinter extension total 8,273,095 bytes.
This excludes the interpreter shared with the runner, TkDND, compression and fonts. Reading file
sizes does not exercise the graphics device. The toolkit probe created and destroyed a hidden Win32 root.
X11, Wayland/XWayland, Steam Deck, assistive technologies and a release Python distribution need hardware
or package tests. Approval renders use a synthetic model and the installed toolkit. The Windows release build without icon resources produced a 772 KiB setup binary and a 446 KiB launcher on the same host.

## Revisit when

The package lacks a usable Tk distribution, XWayland is unavailable on a target, or testing identifies
an accessibility or text-shaping issue the adapter cannot resolve.
