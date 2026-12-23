# Module layout and module kinds

## What it is

Where each of the game's modules lives in the guest address space, which is also the host address space: the
lifted C contains absolute guest addresses (branch targets, `ADRP` results, return addresses), so the generator and
the runtime must agree on every module's base before any C is written. `recomp/layout.py` is the one place that
decides it; `recomp/gen.py` writes its result beside the generated C.

## How it works

### Guest addresses

The ExeFS modules come first, in Horizon's load order (`main`, `subsdk0`..`subsdk9`, `sdk`; `rtld` is left out
because the host links the modules itself), from `0x7000000000`, each base aligned to 2 MiB. Then one slot per NRO
(below). Everything must end below 2^39, the limit of the addresses IPC buffer descriptors can carry; the layout
refuses anything above. 1.1.1: `main` first (an image of 13.75 MiB), `sdk` at the next 2 MiB boundary (15.94 MiB),
then the 128 MiB slot `nro0`; the whole layout spans 158 MiB. The exact bases are in `build/generated/1.1.1/layout.json`.

The result is written twice, both marked as generated: `layout.json` (for the tools) and `layout.h` (for the runtime:
`MOD_<NAME>_BASE`, `MOD_<NAME>_SIZE`, `MOD_<NAME>_IS_NRO`, `MOD_COUNT`, `MOD_LIST(X)`).

### Module kinds

A module file is an NSO (the ExeFS: compressed segments, "NSO0" at 0) or an NRO (a module loaded at run time
through `nn::ro`: the file is the image, "NRO0" at 0x10). After the container, both have the same contents: MOD0,
the dynamic section, symbols, relocations, `.eh_frame_hdr`. `recomp/executable.py` opens either by its magic and
gives the generator one interface (`Executable`: kind, build id, segments, image, symbols, relocations, init/fini);
nothing past it asks which kind it holds except the layout, whose job is to put each kind in its place.

### The NRO slot

The game proper is a 24.7 MiB NRO that `main` unpacks and loads through `nn::ro` at run time. It is lifted ahead of
time like the NSOs (setup captures it as a file, `nro-capture.md`), so its base must be known before it is ever
loaded: a slot of 128 MiB is reserved after the ExeFS modules, so adding the NRO later moves nothing already generated.
The NRO and its `.bss` take `0x44fe000` bytes (24.7 MiB and 45.4 MiB, measured on the capture; phase 3's 64 MiB slot
did not hold them). When the game asks `nn::ro` to load it, the runtime moves it into the slot
(`nro-module.md#mapping`).

### Lifting one module alone

`recomp/gen.py --module FILE [--name NAME] [--base ADDR] --out DIR` lifts one file into `DIR/NAME/` without touching
the other modules' C. Its place comes from, in order: the `layout.json` an earlier run wrote to `DIR`; else, when the
file sits in an ExeFS of a supported version, that ExeFS's layout (then written to `DIR`); else `--base`. The checks
(`layout.place`): a name the layout knows must keep its base and kind (an NSO cannot go into the NRO slot), its image
must fit its slot (an ExeFS module must have the size the layout was made for), and a new name needs a page-aligned
`--base` that overlaps nothing and ends below 2^39. Lifting `main` alone into an empty folder and then `sdk` alone
gives byte-identical C to one `--exefs` run (measured on 1.1.1; date and machine in
[lifter.md](lifter.md#how-to-test-it)).

### The generated-file marker

Every file made from the game's code (the C chunks, tables, manifests, `layout.json`, `layout.h`, `patches.h`, the
coverage report) starts with the marker `GENERATED_MARKER` of `recomp/layout.py`. `tools/git/check_content.py`, run by
the pre-commit hook and the gate, refuses any file whose first bytes carry it, wherever it was copied to. The two
sources spell the marker in two parts so they do not carry it themselves; a test checks they agree.

## What the console does

Horizon loads the ExeFS modules at a randomised base (ASLR) in the process's address space and `nn::ro` maps an NRO
wherever there is room. The code is position-independent, so any base works.

## What we do the same and where we differ

| Subject | Same | Different, why |
|---|---|---|
| Bases | the modules' order and alignment | fixed instead of random: the lifted C holds absolute addresses, so the base is decided once, at generation time. The game cannot tell (it reads addresses, it never assumes them) |
| NRO | loaded through `nn::ro` when the game asks | mapped at the reserved slot, with its lifted code already in the executable |
| `rtld` | | not loaded: the host links the modules and resolves the imports |

## Options

`recomp/layout.py` has no options of its own; its constants are `FIRST_BASE` (`0x7000000000`), `ALIGN` (2 MiB),
`NRO_SLOT` (64 MiB) and `ADDRESS_LIMIT` (2^39). `recomp/gen.py --module/--name/--base` choose a single module's place
(above).

## How to test it

- `uv run python -m unittest discover -s tests` (`test_modules_layout.py`: order, alignment, slot sizes, the 2^39
  limit, every refusal of `place`, the marker in both outputs, NSO and NRO through one loader; `test_gen.py`: an NRO
  lifted into its slot, an NRO of no supported version refused without `--no-sites`, a module alone matching the
  ExeFS run).
- `uv run python recomp/nro.py FILE` and `uv run python recomp/nso.py FILE` print a module's segments and symbols.

## Known problems

- The 64 MiB slot is a choice: the 1.1.1 NRO file is 24.7 MiB; its image plus `.bss` must fit, which phase 4 checks
  when it captures the NRO. A larger slot moves nothing that comes before it.
- A module lifted alone under a new name (`--base`) is not added to `layout.json`.

## Code files

| File | Role |
|---|---|
| `recomp/layout.py` | bases, slots, `place`, `layout.json` / `layout.h`, the marker |
| `recomp/executable.py` | one loader for both kinds |
| `recomp/nso.py`, `recomp/nro.py` | the two containers |
| `tools/git/check_content.py` | refuses files carrying the marker |
