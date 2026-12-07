# 0011. Virtual amiibo without Nintendo's keys

Status: accepted (phase 10, 2026-12-07). Follows `0004-services-at-the-ipc-boundary.md` (nfp:user is answered at the IPC
boundary) and the project rule that no key, firmware or anything of Nintendo's is asked for, stored or shipped
(`AGENTS.md`).

## Question

The owner wants the game to be able to use amiibo, as the other projects allow. On a console the figure's owner settings,
write counter and application area are encrypted on the tag with Nintendo's amiibo keys, and the system service decrypts
them. What does the runtime hold to the reader without the keys?

## Options weighed

1. **Ask for the amiibo key file and decrypt the player's dumps** (what the open emulators do, so a dump carries its
   progress). Rejected: it breaks the no-keys rule, and the keys are Nintendo's.
2. **Hold the dump to the reader and answer everything from it as if the encrypted parts were plain** (the owner's old
   project's loader). Rejected: it misreads the encrypted bytes as data; the game would see noise as a nickname and an
   application area.
3. **Use the dump's clear parts and keep the rest in the runtime's own per-figure record.** The tag's UID and model
   block are stored in the clear and are all the game needs to recognise a figure; owner settings, counter and
   application area live in `<save-dir>/amiibo/<uid>.rec`, created empty like an unregistered figure on a console, and
   filled as the game registers and writes. No key; the data is the runtime's own; the cost is that a figure's real
   progress (inside its encrypted pages) does not come from the dump.
4. **Do nothing** (a console with no amiibo): rejected by the owner's requirement.

## Choice

Option 3, behind a tag source interface (`runtime/nfc/`): "nothing presented" is the default source and "a virtual amiibo"
the second, so `nfp.c` has one state machine. See `docs/dev/reference/amiibo.md`.

## What would make us revisit it

A game that refuses a figure because its application area is empty where a used figure's is not, found when the owner
tests with his own figures; the owner allowing the keys (they would be the player's own, found on the PC, never shipped).
