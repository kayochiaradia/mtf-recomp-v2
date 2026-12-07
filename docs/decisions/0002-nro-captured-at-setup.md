# 0002. The game's NRO is captured at setup, by running `main` itself

Status: accepted (plan section 3; built in phase 3, 2026-12-06).

## Question

The game's code is not in the ExeFS. `main` is a boot stub (`nxboot`, about 600 KB of code) whose threads unscramble
and unpack a 24.7 MB NRO out of `main`'s own data segment, then load it with `nn::ro`. How does the PC build get that
NRO, so it can be lifted ahead of time?

## Options weighed

1. **Run `main` once at setup, lifted, on our kernel, until it hands the NRO to `ldr:ro`.** The bytes come from the
   game's own code; the NRO's SHA-256 is checked against the NRR the RomFS holds, which proves the capture is the
   module the console loads.
2. **Re-implement the unpacker in Python.** Needs the stub's obfuscation and stream format understood and kept in step
   with any update; a mistake gives a wrong module that may still lift.
3. **Ship the NRO, or a patch to make it.** Forbidden: nothing of the game in the repository.
4. **Capture on every launch.** Costs about 0.2 s and the whole unpack at each start, and the NRO could not be lifted
   ahead of time (no JIT, no emulation).

## Choice

Option 1. A restricted boot (no window, no audio) runs `main` and `sdk` lifted until `MapManualLoadModuleMemory`. The
`ldr:ro` service writes the image to `build/game/<version>/nro/<sha256>.nro` with `capture.json`, checks the hash
against the NRR the game registered and against `.nrr/nrr.nrr` read from the player's copy, and ends the process with
exit code 0 (84 when the hash is not registered). nxnative's NSP script does the same capture (its notes: about 2 s);
here it takes about 0.19 s from process start on the machine of `docs/dev/reference/nro-capture.md`.

## Consequences

- Phase 3 needs a kernel, memory and the services the stub reaches (sm, lm, appletOE, pctl, time:u, fsp-srv,
  ldr:ro): the same ones the full boot needs first, so none of the work is setup-only.
- The NRO is lifted by phase 2's lifter (`tools/cpu/lift_coverage.py --module` on the capture: 1 unhandled word, in
  the NRO header, not reachable).
- At run time `nn::ro` maps the already lifted module at its reserved slot (`0x7001e00000`, `recomp/layout.py`).

## Revisit if

- an update changes the stub so that it needs services the restricted boot does not answer (the boot stops with a
  fatal error naming the service and command);
- the capture's hash stops matching the NRR (exit 84).

Code: `runtime/sdk/services/ldr_ro.c`, `runtime/sdk/fs/romfs.c`, `tools/prepare/romfs.py`.
Reference: `docs/dev/reference/nro-capture.md`.
