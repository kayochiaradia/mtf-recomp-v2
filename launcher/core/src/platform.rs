//! The seam between the launcher's logic and the operating system: what [`crate::flow`] asks of it. Windows' is
//! `launcher/app/src/windows/`, the portable one (any system std runs on, no window and no job) is
//! `launcher/app/src/portable.rs`; the tests' is a scripted one (`flow.rs`).
//! doc: docs/dev/reference/launcher.md#the-platform-seam

use std::ffi::OsString;
use std::path::{Path, PathBuf};

use crate::command::GameCommand;
use crate::output::Report;
use crate::steam::Steam;

/// How a started game ended.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Ended {
    /// The exit code of the last of its processes to end: the game itself, or the run it restarted from its settings
    /// menu (`runtime/ui/ui_main.c`), which the launcher follows. On Windows a 32-bit value (crashes are 0xC...).
    pub code: i64,
    /// The process that ended last, and the one the launcher started.
    pub pid: u32,
    pub first_pid: u32,
    /// What the started process wrote on its standard error (a restarted run writes elsewhere).
    pub report: Report,
}

/// What came of starting the game.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Run {
    /// The system could not start the program: its words.
    StartFailed(String),
    Ended(Ended),
}

pub trait Platform {
    /// The user's interface languages, most preferred first (BCP 47 tags: "pt-BR", "en-US").
    fn ui_languages(&self) -> Vec<String>;
    /// This processor's x86-64 level (`cpu::level`).
    fn cpu_level(&self) -> u8;
    /// An environment variable, when set and not empty.
    fn env(&self, name: &str) -> Option<OsString>;
    fn is_file(&self, path: &Path) -> bool;
    /// Takes the installation's one-instance lock for the launcher's life; false when another launcher holds it.
    fn claim_instance(&mut self, key: &str) -> bool;
    /// Whether one of these programs runs (a game started without this launcher, from a terminal).
    fn game_running(&self, programs: &[PathBuf]) -> bool;
    /// Brings the window of the running game (one of these programs) to the front, waiting a while for it to open;
    /// never forced past the system's rules (`docs/dev/reference/window.md#the-focus`).
    fn bring_to_front(&mut self, programs: &[PathBuf]);
    /// Starts the game and waits until it, and any run it restarts, has ended. If the launcher ends first, the game
    /// must not outlive it unwatched (Windows: a job that ends with the launcher).
    fn run(&mut self, command: &GameCommand) -> Run;
    /// Whether the next two find the game's window on this system.
    fn reaches_the_window(&self) -> bool;
    /// Asks the running game to close as its window's X does, so it saves; false when no window was there to ask.
    fn close_game(&self, programs: &[PathBuf]) -> bool;
    /// Ends the running game at once (the player's choice, after `close_game` had its time).
    fn end_game(&self, programs: &[PathBuf]);
    /// Steam on this PC, when it is installed.
    fn steam(&self) -> Option<Steam>;
    /// Tells the player something went wrong, and returns when they have read it.
    fn tell(&mut self, title: &str, text: &str);
}
