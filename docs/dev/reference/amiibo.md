# amiibo (nfp) and the virtual amiibo

## What it is

The game's amiibo library (`nn::nfp`) talks to the service `nfp:user` (`services.md#nfpuser`). The service is a state
machine over the NFC readers of the controllers; what is held to a reader comes from a **tag source**
(`runtime/nfc/`). The default source holds nothing, so the runtime answers as a console with NFC on and no amiibo
presented. The second source is a **virtual amiibo**: the player points at a dump of a figure they own and the
service behaves as if that figure were on the reader. There is one code path in the service for both.

No key of Nintendo's is used, asked for or stored (decision `0012-virtual-amiibo-without-keys.md`).

## How it works

### The dump

`amiibo_dump.c` reads an NTAG215 image of 532, 540 or 572 bytes (the tag's 133 pages without the password and
acknowledge pages, all 135 pages, or those and the tag's 32-byte signature). It reads **only what the tag stores in
the clear**: the 7-byte UID (page 0 bytes 0..2, page 1; the two check bytes are verified, which is how a file that is
not a dump is refused) and the model block, bytes 0x54..0x5B: character (2 bytes, big-endian), variant, figure type,
model number (2 bytes, big-endian), series, and a constant 02. Anything else, in particular the encrypted owner
settings, the write counter and the application area, is never read, never decrypted. A capability container that is
not `F1 10 FF EE` or a model block not ending in 02 is logged and the dump is used as it is. The model numbers are
shown as numbers; no table of names is shipped.

### The record

What a console keeps encrypted on the tag is the runtime's own record per figure, `<save-dir>/amiibo/<uid>.rec`
(`amiibo_record.c`): registered or not, the nickname (UTF-8, 0x29 bytes), the owner Mii (0x58 bytes), the first and last
write dates, the write counter, the application area (0xd8 bytes) and its access id. It is written whole through
`plat_file_replace` (a crash leaves the old file or the new one), ends in a checksum and is never replaced when it is
damaged: the load fails (the service answers 2115-0144) and the log names the file. A figure with no file is a new one:
unregistered, with no application area, as a console treats an unregistered amiibo. One figure has one application area
(the console's), with one access id; creating a second answers 2115-0168.

### The owner Mii

A registered figure's `RegisterInfo` carries the owner's Mii (`nn::mii::CharInfo`). The console's Mii database is not
here, so the runtime builds one: a create id from the UID, the nickname in the name field, every look field zero. It is
**not** the console's default Mii and its look is not verified against `nn::mii`; a game that draws the owner Mii will
show the first face, hair and colours of each table. Registering (a nickname) is `nfc_register_held`; the console's
amiibo settings applet is not served (the game's `StartNicknameAndOwnerSettings`, `StartGameDataEraser` and
`StartRestorer` need a library applet).

### The tag source

`nfc.h`: a source has `held(self, &tag)`. `NFC_SOURCE_NONE` (the default) holds nothing; `nfc_present` makes the
virtual source the active one and `nfc_remove` goes back. Listeners (an Observer) hear every change, on the thread that
made it. The service registers one per IUser; its callback re-evaluates the devices:

| Device state | Event | Becomes |
|---|---|---|
| 1 SearchingForTag | a tag is held at its reader | 2 TagFound, the activate event signalled |
| 2 TagFound, 4 TagMounted | the tag leaves (or sits at another reader) | 3 TagRemoved, the deactivate event signalled, the mount ends |
| 0 Initialized, 3 TagRemoved | StartDetection | 1 SearchingForTag; at once 2 when a tag is held |
| 2 TagFound | Mount | 4 TagMounted (the record is loaded) |
| 4 TagMounted | Unmount | 2 TagFound; what was not flushed is dropped |
| any | StopDetection, FinalizeNfp | 0 Initialized |

A tag is held at the first reader that exists (No1, else the next, Handheld last). Mount: ModelType 0 (amiibo), MountTarget
1 Rom, 2 Ram or 3 both. With the Rom mount: `GetCommonInfo`, `GetRegisterInfo` (2115-0120 while unregistered),
`GetModelInfo` (any mount); with the Ram mount: `OpenApplicationArea` (2115-0128 without an area, 2115-0152 for another
access id), `GetApplicationArea`, `SetApplicationArea` (in memory), `Flush` (the write counter counts up, the record is
written), `CreateApplicationArea` and `RecreateApplicationArea` (written at once). `GetTagInfo` answers from TagFound.
`Restore` and the extended application area, on a mounted tag, stop the run naming the command: the console's answer
is not known.

### Presenting a tag

| How | What |
|---|---|
| `--amiibo <file>` | held to the reader at the first search for a tag (a path, or a file name inside the amiibo folder) |
| `<amiibo-dir>/present.txt` | while any device is searching it is read every 200 ms: its first line is a file name to hold to the reader, or `remove`; a changed line is applied, the same line twice is not |
| `nfc_present(path, why, cap)`, `nfc_present_tag`, `nfc_remove()`, `nfc_list()`, `nfc_register_held(name)` | the calls a menu or a launcher makes (`nfc.h`); `nfc_list` returns each dump of the folder with its UID and model numbers |

`--amiibo-dir` (default `build/amiibo`) is where the player's dumps live. Nothing is downloaded.

## What the console does

An amiibo is an NTAG215 tag read by the NFC reader in a controller. Its model block is public; the owner settings and
the application area are encrypted with Nintendo's keys and kept on the tag. The system service hides that: the game
mounts the tag and reads the structures `ModelInfo`, `CommonInfo`, `RegisterInfo` and its application area.

## What we do the same and where we differ

| Subject | Same | Different, and why |
|---|---|---|
| Device states, events, commands, structure layouts | switchbrew's | |
| The tag's UID and model block | read from the player's dump | |
| Owner settings, write counter, application area | the same results through the same commands | kept in the runtime's record, not in the dump: no key is used (decision 0012); a dump's own encrypted data is ignored, so a figure's saved progress does not come from the dump |
| One reader per tag | | the tag is held at the first reader that exists |
| Tag removal | the deactivate event, the mount ends | a person cannot remove the tag by hand: `remove` in `present.txt` or `nfc_remove` |
| The owner Mii | | built, not the console's default (above) |
| Restore, extended application area on a tag | | a named stop: the console's answer is not known |

## Options

`amiibo-dir`, `amiibo` (`build.md#options`).

## How to test it

`mtf-recomp-selftest --selftest=NAME`:

| Test | Checks |
|---|---|
| `amiibo-dump` (`test_amiibo.c`) | the three sizes, every model field, the UID, the refusal of another size and of wrong check bytes, an unusual capability container accepted |
| `amiibo-record` | blank record of a new figure, registering (UTF-8 cut at a character, the Mii's name), the file's size, the round trip, another figure's own file, a damaged file refused and left alone |
| `nfc-source` | the default source, listing the folder, presenting by name, replacing a tag (removal then arrival), removal, refused files, listeners called and unlinked, `present.txt` and the option, not read while nobody searches |
| `services-nfp-tag` (`test_nfp.c`) | with a tag presented: searching, found (event), tag info, mount arguments, model, common and register info, area create, open, mismatch, get, set, drop without flush, flush, registered, removal while mounted (event, state 3, 2115-0073), searching again, the data kept, a tag already on the reader found at once |

The dumps are built in the tests from nothing: no real amiibo data is in the repository.

## Known problems

- **Not verified with a real figure**: the parser has read only synthetic dumps built from the layout above. The
  owner's own dumps are the test: `docs/user/amiibo.md` says how to present one.
- The results 2115-0065, -0068, -0120, -0128, -0144, -0152 and -0168 are switchbrew's descriptions for module 127 (the
  twin list) applied to 115; 2115-0113 (a write failed) and the choice of 0120 for an unregistered figure are
  assumptions. `TagInfo`'s protocol 1 and tag type 2 are yuzu's values (a fact read, no code).
- The search was read in the game's code, not seen running: the measured route leaves the court and ball screen before
  it asks for one (`game/amiibo.md`, with what the figure changes: the ball's colour).
- The Mii of a registered figure is the runtime's own (above); the amiibo settings applet is not served.
- A dump in the encrypted-then-rearranged layout some tools write (the "decrypted" form) is not a tag image: its UID
  check bytes fail and it is refused with a sentence saying so.

## Code files

`runtime/nfc/` (`nfc.h/.c`, `amiibo_dump.h/.c`, `amiibo_record.h/.c`, `README.md`), `runtime/sdk/services/nfp.c`,
`runtime/core/base/cfg_table.toml` (the two options), `runtime/tests/test_amiibo.c`, `test_nfp.c`.
