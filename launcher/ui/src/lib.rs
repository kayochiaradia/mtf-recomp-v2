//! What the launcher's window and the setup program's share: the palette and fonts ([`appearance`]), the controls
//! ([`controls`]), the CPU painter ([`raster`]), pictures without a window ([`picture`]), the event loop ([`desktop`])
//! and the layout check of their tests ([`check`]). Nothing here knows the game or its preparation.
//! doc: docs/dev/reference/launcher.md#the-shared-look
#![forbid(unsafe_code)]

pub mod appearance;
pub mod check;
pub mod controls;
pub mod desktop;
pub mod picture;
pub mod raster;

/// Why a window or a picture could not be made.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// A font or a picture of the package is missing or unreadable: its path and the reason.
    Asset(String),
    /// The system refused a window, a surface or a file.
    System(String),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Asset(s) | Self::System(s) => f.write_str(s),
        }
    }
}

pub(crate) fn system(error: impl ToString) -> Error {
    Error::System(error.to_string())
}
