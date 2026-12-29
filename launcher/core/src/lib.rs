//! The launcher's logic, free of any operating system: what `MTF Recomp.exe` decides and says, from the facts its
//! platform gives (decision 0014, `docs/dev/reference/launcher.md`). The program's four parts:
//!
//! - [`install`]: finding the installation (where the game's program is) and whether this processor runs it ([`cpu`]);
//! - [`command`]: the game's command line from the launcher's few options and the player's own arguments;
//! - starting and watching the game is the platform's ([`platform::Platform::run`]); [`output`] reads what the
//!   game writes on its standard error;
//! - [`report`] and [`texts`]: telling the player what happened, in their language ([`languages`]).
//!
//! [`flow`] runs them in order over a [`platform::Platform`], the seam between them and each system. The window
//! (decision 0019) adds [`home`], what it shows and does, and [`settings`]: the player's settings file under the rows
//! made from the runtime's table ([`rows`]), for what this PC has ([`facts`]), in the game's own [`folders`], and
//! [`save_import`], a save from elsewhere made the player's, and [`mods`], both out of a `.zip` too ([`zip`]), and puts it
//! among [`steam`]'s games. [`neural_model`] puts the player's DLSS 5 file where the game looks for it.
#![forbid(unsafe_code)]

pub mod command;
pub mod cpu;
pub mod facts;
pub mod flow;
pub mod folders;
pub mod home;
pub mod install;
pub mod languages;
pub mod mods;
pub mod neural_model;
pub mod output;
pub mod platform;
pub mod report;
pub mod rows;
pub mod save_import;
pub mod settings;
pub mod steam;
pub mod texts;
pub mod toml_lines;
pub mod zip;

/// A file of the project, for the tests that check the launcher against the runtime's sources and documents.
#[cfg(test)]
pub(crate) fn repo_file(relative: &str) -> std::path::PathBuf {
    std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../..").join(relative)
}
