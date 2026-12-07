# 0003. The SDK runs lifted; host code replaces only what cannot run

Status: accepted (phase 3, 2026-12-06).

## Question

The game links against the SDK (`sdk`, 47,907 functions). For each SDK function the game reaches, does the PC run the
SDK's own code, lifted, or a host function written to behave the same?

## Options weighed

1. **Lifted first.** The SDK's code runs as lifted C; what lies under it (SVCs, system services in other processes)
   is implemented by the host at that boundary. Host code replaces an SDK function only where the lifted code cannot
   run correctly on a PC (graphics below NVN2, later phases).
2. **Host first (mkw-recomp, nxnative).** Each SDK function the game reaches is replaced by name with a host
   function. Fast to bring up, but every replacement is a re-implementation of Nintendo's behaviour that has to be
   kept right by hand, including side effects the game never documents (allocator state, internal locks, the order of
   service calls).

## Choice

Option 1, with these rules:

- the default for a name is the SDK's own lifted code;
- below it, SVCs reach `runtime/core/kernel` and service requests reach `runtime/sdk/services`
  (decision 0004);
- a host replacement is registered by name (`runtime/cpu/hostfn.c`, the registry of a later phase) only when the
  lifted function cannot work here, with the reason written next to it and a test; its `docs/coverage.tsv` row says
  `host`;
- a name no module defines is bound to a trap that names it when called; nothing returns silently.

## What phase 3 measured

The boot to the NRO capture runs 1,186 to 1,190 distinct guest functions (`--fnprof`; a few contention paths depend on
thread timing), all lifted: 65 of them are entry points of `main`'s and `sdk`'s imports (60 SDK functions `main` calls,
plus `nnMain` and others the SDK calls back). No SDK function is replaced on the host. The work below them: 23 distinct
SVCs (about 240 calls; the lock SVCs vary by a few with thread timing) and 44 distinct IPC commands. Two bugs the
host-first approach would have hidden were found because the SDK's own code ran: the SDK maps a thread stack from
`main`'s `.bss` (`MapMemory` from CodeData), and it clones a domain session and expects the clone to share the domain
(`docs/dev/symptoms.md`).

## Revisit if

- a lifted SDK function is too slow on the frame's path (measure first, then replace by name with a test that
  compares against the lifted one);
- a later phase reaches code whose behaviour depends on hardware below the service boundary (GPU, audio DSP).

Code: `runtime/core/loader/link.c`, `runtime/core/boot/boot.c`, `runtime/cpu/hostfn.c`.
Reference: `docs/dev/reference/loader.md#relocations-and-import-binding`.
