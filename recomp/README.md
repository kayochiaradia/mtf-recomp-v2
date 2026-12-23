# recomp

The generator: translates the AArch64 code of the game's modules (`main` and `sdk` of the ExeFS now, the NRO that
`main` unpacks in a later phase) to C, one function each. Its output goes to `build/generated/<version>/`, never to
git. How it works: [docs/dev/reference/lifter.md](../docs/dev/reference/lifter.md) and
[layout.md](../docs/dev/reference/layout.md).

Run: `uv run python recomp/gen.py --exefs build/game/1.1.1/exefs --jobs 12` (every module), or
`uv run python recomp/gen.py --module FILE [--name NAME] [--base ADDR] --out DIR` (one module alone).

| File | What it does |
|---|---|
| `gen.py` | The generator's driver: places the modules, discovers functions, emits chunked C in parallel, writes tables and manifests. |
| `lifter.py` | Lifts one integer, memory, branch or system instruction word to C. |
| `simd_c.py` | Lifts one FP, AdvSIMD, crypto or CRC32 instruction word to C over `runtime/cpu/simd.h`. |
| `flags.py` | Keeps NZCV in function-local variables and decides where they are written back. |
| `regs.py` | Keeps the most used guest registers of a function in C locals and decides where they are synced. |
| `jumptables.py` | Resolves the targets of a computed `br` (jump tables) statically. |
| `branches.py` | Decodes the targets of direct branches, for a whole `.text` or one word. |
| `module.py` | One module at its base: its words, its function seeds, a cache of lifted instructions. |
| `executable.py` | Opens a module file as an NSO or an NRO behind one interface. |
| `nso.py` | NSO loader: header, lz4 segments, build id, segment hashes, MOD0, dynamic symbols and relocations. `uv run python recomp/nso.py FILE...` prints a summary. |
| `nro.py` | NRO loader on top of `nso.py`'s MOD0 code. `uv run python recomp/nro.py FILE...` prints a summary. |
| `layout.py` | Chooses every module's guest base and the NRO slot, places one module alone, writes `layout.json`/`layout.h`, holds the generated-file marker. |
| `patches.py` | Reads the patch table (`set`, `site`, `spin` lines) and checks it against a module. |
| `sites.py` | Checks every row of the site tables of `versions.py` against its module before the workers start: the instruction's form, inside `.text`, one table per instruction, bypasses that write no flags. |
| `versions.py` | Supported builds (with the NRO each loads), verified loop, scene-scale and frame-rate sites, and `detect(exefs)`, which returns the version or names the build id found. |
| `LICENSE.mkw-recomp` | Licence of mkw-recomp (MIT), the source of the files above that say so. |
| `LICENSE.totk-pc-recomp` | Licence of totk-pc-recomp (MIT), mkw-recomp's source for the lifter, `simd_c.py` and `runtime/cpu/`. |
