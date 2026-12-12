//! Shared engine of the interactive and headless setup modes.
#![forbid(unsafe_code)]
pub mod demo;
pub mod engine;
pub mod headless;
pub mod messages;
pub mod model;
pub mod options;
pub mod package;
pub mod payload;
pub mod protocol;
mod relay;
pub mod tree;
pub mod view;
#[cfg(feature = "window")]
pub mod window;
