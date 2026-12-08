# docs/decisions

One note per decision that shapes the system (ARCHITECTURE.md section 12): the question, the options weighed, the
choice, what was measured, and what would make us revisit it. A new note takes the next number:
`NNNN-title.md`.

| File | Decision |
|---|---|
| `0001-guest-address-equals-host-address.md` | Guest memory sits at the guest's own addresses in the host process, every region at a fixed place below 2^39; why high-entropy ASLR is off. |
| `0002-nro-captured-at-setup.md` | The game's NRO is captured once at setup by running `main` lifted until it hands the NRO to `ldr:ro`, checked against the NRR. |
| `0003-lifted-sdk-first.md` | The SDK runs as its own lifted code; host code replaces an SDK function only where the lifted one cannot run. |
| `0004-services-at-the-ipc-boundary.md` | System services are answered at the IPC boundary (sm, HIPC/CMIF/TIPC), not by replacing SDK functions by name; proposes the matching change to ARCHITECTURE.md. |
| `0005-saves-as-a-journaled-host-folder.md` | A save is a host folder: the game works on a copy, `Commit` copies it to a numbered commit and switches one file atomically. |
| `0006-archive-42-block-index.md` | The archive `42` (one zstd frame) is read through a block index: raw blocks in place, compressed blocks decoded once into a side file. |
| `0007-graphics-at-nvn2.md` | Graphics are replaced at the NVN2 API (the runtime is the driver; plain-data procedures stay the driver's own code); `nv::` and `nn::vi` are SDK overrides; nothing below is emulated. |
| `0008-audio-boundary.md` | Audio: `aud:u` is served by the SDK's own renderer server, lifted, on a thread of the system process; the ADSP is replaced at `nn::audio::dsp` and writes `DeviceSink` output to a host audio sink. |
| `0009-movies-at-codec-api.md` | Movies: `nn::codec`'s video API (decoders, image pools, sync handles) is answered by name with a host decoder behind the `VideoDecoder` seam (libvpx: every movie is VP9); the SDK's demuxer and the game's player stay lifted; the codecs no movie uses are traps. |
| `0010-sm86-encoding-spec.md` | The SM86 encoding specification (NVIDIA's text, taken from `nvdisasm` by mkw-recomp's setup) is never fetched, run or shipped by this project: a developer points at one already on the machine; the player's path is an encoding table of the project's own, covering the 156 instruction classes the game uses. Follow-up 2026-12-07: the table is written from Mesa NAK / nxnative facts and covers 121 of the 139 opcodes (98.8 % of instructions); 18 opcodes have no allowed source, for the owner to decide. Round 2 (same day): those 18 written from the game's own words and NAK's sibling layouts (`tools/sm86table/evidence.py`), the table decodes all 35,045 programs and translates them as a specification does; nxnative now cited by three rows only. Follow-up 3 (same day): the owner's decision, the own table always; no loss (byte-identical GLSL, SPIR-V and interface on every program) and faster (wall 5.4 %, decode 11 %) measured; `auto` removed, a specification only for the checker. |
| `0011-own-font-set.md` | The built-in fonts are the project's own set, shipped with the runtime: text fonts made from pinned Noto fonts (OFL), a button-icon font drawn for the project at the console's code points with one glyph set per controller family; `button-glyphs` defaults to player 1's controller, chosen once at the start (the game keeps each icon it draws); no firmware read, nothing of the console's fonts in the project. |
| `0012-virtual-amiibo-without-keys.md` | amiibo: a dump's clear parts (UID, model block) are held to the reader through a tag source interface; owner settings, counter and application area are the runtime's own record per figure; no key is asked for. |
| `0013-settings-table-as-data.md` | The settings table is a TOML data file; `tools/settings/gen.py` generates the runtime's C table, the players' settings page and `recomplauncher.json`'s settings, and checks the table and its strings; the player's file is `settings.toml`, precedence command line, environment, file, default. |
