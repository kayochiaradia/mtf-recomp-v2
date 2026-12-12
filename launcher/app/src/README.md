# Launcher sources

- `main.rs` starts the launcher on the current platform.
- `portable.rs` implements the portable process and filesystem operations.
- `lib.rs` exposes the Windows job, handle and system functions needed by setup.
- [windows](windows/README.md) contains the Windows platform implementation.
