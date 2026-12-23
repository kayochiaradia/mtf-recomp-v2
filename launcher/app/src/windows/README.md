# Windows platform

- `mod.rs` implements the launcher's platform interface.
- `handle.rs` closes the Win32 handles it owns.
- `job.rs` tracks the game's lifetime through a launcher job.
- `process.rs` identifies running programs and obtains their exit codes.
- `setup_job.rs` places the suspended setup runner in a kill-on-close job and resumes it.
- `system.rs` implements language discovery, instance claiming, Steam's folder and message boxes.
- `window.rs` locates and raises a game's window.
