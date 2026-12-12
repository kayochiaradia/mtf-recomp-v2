//! Small Windows platform services shared with the separate setup executable.
#[cfg(windows)]
#[path = "windows/handle.rs"]
pub mod handle;
#[cfg(windows)]
#[path = "windows/setup_job.rs"]
pub mod setup_job;
