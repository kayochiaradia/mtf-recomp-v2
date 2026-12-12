# Setup sources

- `lib.rs` exposes the engine.
- `engine.rs` supervises a child, reads its output, detects stalls and bounds cancellation.
- `protocol.rs` decodes versioned runner events.
- `tree.rs` owns the runner session or Windows job.
- `package.rs` locates the interpreter and runner beside setup.
- `options.rs` validates arguments and builds the runner command line.
