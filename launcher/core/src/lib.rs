//! The launcher's logic, free of any operating system: what `MTF Recomp.exe` decides and says, from the facts its
//! platform gives (decision 0014, `docs/dev/reference/launcher.md`). The program's four parts:
//!
//! - [`install`]: finding the installation (where the game's program is) and whether this processor runs it ([`cpu`]);
//! - [`command`]: the game's command line from the launcher's few options and the player's own arguments;
//! - starting and watching the game is the platform's ([`platform::Platform::run`]); [`output`] reads what the
//!   game writes on its standard error;
//! - [`report`] and [`texts`]: telling the player what happened, in their language ([`languages`]).
//!
//! [`flow`] runs them in order over a [`platform::Platform`], the seam a window (stage 2) and other systems use.
#![forbid(unsafe_code)]

pub mod command;
pub mod cpu;
pub mod flow;
pub mod install;
pub mod languages;
pub mod output;
pub mod platform;
pub mod report;
pub mod texts;

/// A file of the project, for the tests that check the launcher against the runtime's sources and documents.
#[cfg(test)]
pub(crate) fn repo_file(relative: &str) -> std::path::PathBuf {
    std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../..").join(relative)
}
