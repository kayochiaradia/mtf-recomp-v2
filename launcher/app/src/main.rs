//! MTF Recomp.exe: double-click it and the game opens. It finds the game beside it (an installation) or in the
//! checkout it was built in, starts it when this processor can run it, with the few options playing needs, keeps one
//! game per installation, waits for the game without a window of its own, and says in a message box, in the
//! player's language, why a game that failed ended. The logic is `mtf-launcher-core` (`launcher/core`); this
//! program is its platform.
//! doc: docs/dev/reference/launcher.md
#![windows_subsystem = "windows"]

use std::ffi::OsString;
use std::path::PathBuf;

mod portable;
#[cfg(windows)]
mod windows;

fn main() {
    let extra: Vec<OsString> = std::env::args_os().skip(1).collect();
    let dir = launcher_dir();
    #[cfg(windows)]
    let mut platform = windows::Windows::new();
    #[cfg(not(windows))]
    let mut platform = portable::Portable::new();
    std::process::exit(mtf_launcher_core::flow::run(&mut platform, &dir, &extra));
}

/// The folder the launcher's program is in: the installation, or a checkout's build/. Its own path is unknown only on
/// a broken system; the working folder is the best guess then, and the launcher says what it did not find there.
fn launcher_dir() -> PathBuf {
    std::env::current_exe()
        .ok()
        .and_then(|exe| exe.parent().map(PathBuf::from))
        .or_else(|| std::env::current_dir().ok())
        .unwrap_or_default()
}
