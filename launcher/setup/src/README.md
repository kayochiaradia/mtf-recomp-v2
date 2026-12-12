# Setup sources

- `lib.rs` exposes the engine.
- `engine.rs` supervises a child, reads its output, detects stalls and bounds cancellation.
- `protocol.rs` decodes versioned runner events.
- `tree.rs` owns the runner session or Windows job.
- `package.rs` locates the interpreter and runner beside setup.
- `options.rs` validates arguments and builds the runner command line.
- `messages.rs` maps each runner code to a catalogue key.
- `headless.rs` runs prepare and status for other programs.
- `payload.rs` installs the packaged runtime files under a folder lock.
- `main.rs` chooses the interface language and dispatches the requested mode.
- `model.rs` gates wizard transitions on preview results and derives progress and retry state.
- `window.rs` owns the widget host, dispatches actions and schedules runner work on a cancellable thread.
- `view.rs` turns the model into localized controls and text.
- `widgets.py` draws those controls with Tk and sends input back over private pipes.
- `demo.rs` supplies deterministic approval states without reading a game copy.
- `relay.rs` forwards prepare output byte-for-byte and stops a silent runner after one hour.
