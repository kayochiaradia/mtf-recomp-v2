# The built-in fonts (pl:u)

## What it is

The console's built-in fonts, which a game reaches through `nn::pl` (`GetSharedFontLoadState`,
`GetSharedFontAddress`, `GetSharedFontSize`, which call `GetBuiltInFontData` in this SDK) and the service `pl:u`
(`nn::pl::sharedresource::detail::IPlatformSharedResourceManager`): a shared memory holding the fonts, and where each
lies. The console's fonts are part of its firmware, which this host does not have; the fonts here are made on the PC.

## How it works

`runtime/sdk/services/pl.c` serves two commands, read from the SDK's client (`GetPlatformSharedResourceManager` at
`sdk+0x521e30` and the proxy's methods):

- **2000** (the name is not in the SDK): the shared memory's handle, copied, and its size (raw u32). The client maps
  it read-only and keeps its address.
- **2010** `GetBuiltInFontData`: in, u8 type and u8 flag (`GetBuiltInFontData`'s bool); out, u8 loaded, then at 4 the
  font's record: u8 type, u8 flag, at 8 the u32 offset in the shared memory, at 12 the u32 size. The client turns the
  record into `{type, flag, address = base + offset, size}` (`sdk+0x520ff0`).

`runtime/sdk/services/pl_fonts.c` makes the shared memory once, at the first command: one stand-in font, the file of
the option `shared-font` or else the system's (`plat_system_font`: Arial on Windows, DejaVu Sans where the common Linux
distributions put it), as an 8-byte header and the font:

- the header is what the font engine's decoder (`nn::fontll::ScalableFontEngineHelper::Decode`) takes as "already
  decoded": the marker `7f 9a 02 18`, then the size XOR `0x49621806`, big-endian (nxnative's notes,
  `docs/reference/services.md` "Shared font address");
- the offset given is past the header (as the console's: the offset and size do not count the header), so a reader
  that hands the address to the font engine or FreeType gets the font itself.

Every type 0 to 5 gets the same font. A type outside 0 to 5 is a fatal error naming it (the console's answer is not
established). The file must be one TrueType or OpenType font (a `.ttc` collection is not), at most 64 MiB.

## What the console does

The system's font data (standard, Chinese simplified and its extension, Chinese traditional, Korean, and the Nintendo
extension with the controller button icons) sits in the shared memory `pl:u` gives, each font at an offset.

## What we do the same and where we differ

- Same: the commands, their layouts, a read-only shared memory, the offset past the header.
- Different: the fonts. The stand-in has no Chinese, Japanese or Korean glyphs where a Latin system font is used, and
  no button icons (the Nintendo extension font's private-use glyphs): text that uses them draws nothing or a
  replacement glyph. The shared memory's size is the font's, page aligned (the console's size is not known).
- Assumption: the record's flag repeats the flag asked with (the game asks with 0); a Switch 2 trace of command 2010
  would verify it.
- Assumption: the types the Switch 2 has (`BuiltInFontTypeOunce`, at most 6 by `GetBuiltInFontDataSet`) are 0 to 5;
  this game asks only for type 0 in the measured run.

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `shared-font` | `MTF_SHARED_FONT` | empty | a TrueType or OpenType file for every built-in font type (empty: the system's) |

## How to test it

`services-pl` (`runtime/tests/test_services.c`): with a made-up font file, command 2010 for two types (record, flag),
command 2000 (handle and size), the mapped header's bytes and the font after it, a short request refused.

## Known problems

- The glyph coverage of a stand-in font (above). A build of free fonts per type (Noto CJK, an icon font of our own) is
  not made yet.

## Code files

`runtime/sdk/services/pl.c`, `pl_fonts.c/.h`; `plat_system_font` in `runtime/platform/*/plat_*_file.c`.
