//! MTF Recomp.exe: double-click it and its window opens, with Play and the game's settings (`home`). `--play`, or any
//! option of the game, starts the game at once. Either way the launcher finds the game beside it (an installation) or
//! in the checkout it was built in, starts it when this processor can run it, with the few options playing needs,
//! keeps one game per installation, waits for it, and says in the player's language why a game that failed ended.
//! The logic is `mtf-launcher-core` (`launcher/core`); this program is its platform and its window.
//! doc: docs/dev/reference/launcher.md
#![windows_subsystem = "windows"]

use std::ffi::OsString;
use std::path::PathBuf;

use mtf_launcher_core::flow::{self, Start};

mod home;
mod portable;
#[cfg(windows)]
mod windows;

#[cfg(windows)]
type System = windows::Windows;
#[cfg(not(windows))]
type System = portable::Portable;

fn main() {
    let args: Vec<OsString> = std::env::args_os().skip(1).collect();
    let dir = launcher_dir();
    let extra = match flow::start(&args) {
        Start::Game(extra) => extra,
        Start::Window => match home::run(System::new(), System::new, &dir) {
            Ok(code) => std::process::exit(code),
            Err(e) => {
                // no window here (its fonts missing, no display): the game itself may still open
                eprintln!("launcher: no window: {e}");
                vec![]
            }
        },
    };
    std::process::exit(flow::run(&mut System::new(), &dir, &extra));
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
