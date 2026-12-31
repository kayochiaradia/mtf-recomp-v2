# Mods

A mod changes the game's movies, music, voices, pictures or models without touching your copy of the game.

## Add one

1. Open **MTF Recomp.exe** and go to **Mods**.
2. Press **Add a mod (.zip)** and pick the file, or press **Mods folder** and put the mod's folder there.
3. Start the game. Mods are read when it starts.

The switch beside each mod turns it off and on. To remove one, delete its folder. If two mods change the same file, the
one whose name comes later in the list wins.

## What a mod looks like

A folder with the mod's name, a folder named `42` in it, and there the files under the game's own names:

```
My music
  42
    snd
      stream
        bgm_wonder_bg.dspadpcm.bfstm
```

How to see the game's names and take its files out, for those who make mods:
[the developers' page](../dev/reference/mods.md#making-one).

## When something is wrong

- **A mod does nothing**: the log (`mods:` lines) says which files it replaced and which the game does not have.
- **A replaced music is the game's own**: a `.bfstm` with blocks above 8,192 bytes does not play in this game, so the log
  names it and the game's own file is used. Make it again with blocks of 8,192 bytes.
- **The game stops**: turn the mods off one at a time. A mod made for another version of the game may not fit.
- Mods are made by others. Only add those you trust, and say which were on when you report a problem.
