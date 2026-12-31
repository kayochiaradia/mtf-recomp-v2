# Mods

A mod is a folder of loose files that stand in for the game's. The game's RomFS holds one big file, the archive `42`
([its page](archive-42.md)), so what a mod replaces are the 8,671 files inside it: 5,474 sounds and pieces of music
(`.bfstm`), 1,747 `.narc` containers (models, layouts), 658 textures (`.ntex`), 164 movies (`.webm`) and others.

## How it works

```
<mods-dir>/
  off.txt                       the names of the mods that are off, one a line
  Classic music/42/snd/stream/bgm_wonder_bg.dspadpcm.bfstm
  Rainy opening/romfs/42/movie/opening/op1.webm      as a mod for the console has it
```

1. **When the game opens its RomFS** (`mods_open`), every folder but those of `off.txt` is walked. Each file gets a
   place after the end of the RomFS image, and `42`'s size in the RomFS's own file table grows over them, so the SDK's
   bounds let the game read there. Nothing is copied or written.
2. **When the game hands its NRO to `ldr:ro`** (`mods_apply`), after the hash check and before the mapping, the file
   table in it is read. For each file a mod has, its record gets the new size and place, and the checksum the new
   file's. The checksum needs the whole file, so this is where time goes: 6 ms for a file of 37 MB in the system's
   cache (2026-12-22, i9-11900K, 329e9b9 with this work).
3. **When the game reads** (`mods_read`), the file's bytes are scrambled as the archive's are, whatever part is asked.
   At most 32 of the mods' files are open at a time, the ones read last: most Linux systems let a process open 1,024.

Names are compared without regard to capitals. Of two mods with the same file the later name wins (`B` over `A`), and
the log says so, as it does for a file the game does not have. The log lists every file replaced: a bug report shows it.

## The archive's table

`archive42.c` finds the table by the code that reads it, as `tools/survey/cra.py` does (its docstring describes the
records, the names, the checksum and the scrambling). The way back is this project's: in each 16-byte block one plain
word gives the CRC-32 of the scrambled word and its low half; four unknown bytes under a known CRC have one answer,
found by running the CRC backwards.

The runtime reads one file through that table itself, the sound archive (`runtime/sdk/fs/archive_file.c`,
[the hits' sounds](audio.md#the-hit-sounds-in-memory)); a mod's in its place is what it reads.

## What the console does

Nothing like it. On a modified console the system's file layer puts whole RomFS files over the game's; here that would
mean one 7.6 GB file per mod.

## What we leave out

- **A list of mods to download**, as mkw-recomp and totk-pc-recomp's players use GameBanana: on 2026-12-22 GameBanana had
  no page for this game (its search knows Mario Tennis Aces, Open and Ultra Smash), and a web search found no mod.
- **Code patches** (`.ips`, `.pchtxt`): the game's code is compiled ahead, so each needs a rebuild of the game, and none
  was found to try it with.

## The launcher's page

`launcher/core/src/mods.rs`, drawn by `launcher/app/src/home/mods.rs`. A `.zip` is unpacked into a hidden folder beside
the mods and then renamed, so a damaged one leaves nothing; what a launcher ended in the middle left goes at the next one. Only files under a `42` folder are taken; a path that would
leave the mod's folder makes the file be ignored. An archive with several folders that each have a `42` becomes several
mods, all of them or none: when one cannot be put in place, those before it are taken back. A name Windows keeps for a
device (`CON`, `nul.txt`) is no file's name. A name that is there is refused, never replaced.

## Options

| Option | Variable | Default | |
|---|---|---|---|
| `mods` | `MTF_MODS` | `1` | 0: the game as it came |
| `mods-dir` | `MTF_MODS_DIR` | `build/mods`; `mods` in an installation's data folder | where they are |

## Making one

`uv run python tools/survey/cra.py list` names every file and `extract PATH... --out DIR` writes them plain, in the
folders a mod needs. A `.webm` is VP9 with Vorbis; a `.bfstm` is Nintendo's stream format, which the community's tools
write, with blocks of 8,192 bytes (0x2000) or less: the game's player gives up on larger ones without a sound
(`NRO+0x44460`, `0x4488C`; all 5,474 of its own have 0x2000). `mods_apply` reads the size and leaves the game's own file in
place of such a one, with a line in the log. The file's length is free. A `.narc` holds several members, each packed:
`cra.py` reads them (`narc_members`, `unpack`), no tool here writes one yet.

## How to test it

- `--selftest=fs-mods-scramble`: all 8 variants against `cra.py`'s results. `fs-mods-table`: the names, a record
  rewritten. `fs-mods-overlay`: a made-up RomFS, two mods over one file, one off, the console's layout, reads that cut
  blocks, the checksum as the game takes it. `fs-mods-stream`: a music file's block size, and one with larger blocks left
  out.
- `cargo test` in `launcher/` (`mods.rs`): adding, refusing, turning off and on.
- With the game (2026-12-22): the ten movies of the main menu replaced by another movie, 37 MB against 0.07 to 25: the
  menu played it, and the same route without the mod was as before. Three of the menu's pictures (`.ntex`) traded among
  themselves: each card showed the other's. Not tried: a replaced sound or model.

## Known problems

- The game may keep facts of a file elsewhere: `snd/-oco-.bfsar` has the streams' own data (volume, loop), and a model's
  size may be planned for. A much larger model or texture can run the game out of memory.
- A mod changes what one player sees; in a LAN match both should have the same.
- A file changed while the game runs is read as it is then, and its checksum no longer matches.

## Code files

`runtime/sdk/fs/mods.c/.h`, `archive42.c/.h`, `romfs.c` (`add_mods`), `runtime/sdk/services/ldr_ro.c`;
`launcher/core/src/mods.rs`, `zip.rs`; `runtime/tests/test_mods.c`.
