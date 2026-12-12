//! Shared engine of the interactive and headless setup modes.
#![forbid(unsafe_code)]
#[cfg(feature = "window")]
mod appearance;
#[cfg(feature = "window")]
mod capture;
#[cfg(feature = "window")]
mod controls;
pub mod demo;
#[cfg(feature = "window")]
mod desktop;
pub mod engine;
pub mod headless;
pub mod messages;
pub mod model;
pub mod options;
pub mod package;
pub mod payload;
pub mod protocol;
#[cfg(feature = "window")]
mod raster;
mod relay;
#[cfg(feature = "window")]
mod screen;
pub mod tree;
pub mod view;
#[cfg(feature = "window")]
pub mod window;

#[cfg(test)]
fn test_python() -> std::ffi::OsString {
    std::env::var_os("MTF_SETUP_TEST_PYTHON")
        .unwrap_or_else(|| if cfg!(windows) { "python".into() } else { "python3".into() })
}
