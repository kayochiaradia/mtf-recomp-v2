# runtime/input

(Phase 5a.) The game's controllers below the `hid` service (`runtime/sdk/services/hid.c`): the shared memory in the
format this SDK's own code sets up, its sampling, and the controller device. Reference: `docs/dev/reference/input.md`.

Layer: beside `sdk` (`ARCHITECTURE.md` section 3); `hid.c` and the composition root include `hid_shmem.h`.

| File | Contents |
|---|---|
| `pad.h` | `PadDevice`: one controller as hid sees it (style, device type, colours, its state at a time), the Controller seam of `ARCHITECTURE.md` section 4 |
| `pad_script.c` | The scripted Pro Controller: `--pad-script <file>`, steps by time since the run started; without a file, connected with nothing pressed |
| `hid_shmem.c/.h` | The 0x40000-byte shared memory: the console's format, the npads (style set, colours, properties, the seven style lifos), connecting and disconnecting the controller on No1, the 4 ms sampler thread |

Self-tests: `input-pad-script`, `input-hid-shmem`, `input-hid-service` (`runtime/tests/test_input.c`).
