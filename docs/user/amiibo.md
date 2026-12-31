# amiibo

The game can ask for an amiibo. This runtime has no NFC reader: by default it answers as a console with NFC switched
on and no figure on the controller, which is also what lets the game go on.

## Using your own figures

You need a **dump of a figure you own**, made with a tool of your choice from the figure itself: a file of 532, 540 or
572 bytes (the NTAG215 tag's memory). Nothing is downloaded and nothing of Nintendo's is needed: the runtime reads only
the part of the dump that is not encrypted (the tag's serial number and which figure it is) and keeps the rest of the
figure's data (its nickname, its write counter, what the game saves on it) in its own file in your save folder, under
`amiibo/`.

1. Put the dump in the amiibo folder (`build/amiibo`, or the folder you give with `--amiibo-dir`).
2. Hold it to the reader when the game searches for an amiibo, in either way:
   - start with `--amiibo <file>` (a path, or the file's name inside the amiibo folder): the figure is on the reader as
     soon as the game starts searching;
   - or, while the game is searching, write the file's name as the only line of `present.txt` in the amiibo folder;
     the game finds it within a fraction of a second. Writing `remove` takes it off the reader again.

You can also choose the figure from the game's settings menu (F1, or + and - together): **Game > amiibo** lists the dumps
in the amiibo folder; choosing one holds it to the reader, and **Take it away** removes it.

The game's own screens tell you what it does with it. A figure that has never been used is a new one for the game
(its nickname is not set); its data is kept in `<save folder>/amiibo/`: delete that folder to start every figure afresh.

A file that is not a dump (wrong size, or not an NTAG215 image) is refused with a message in the log saying what is
wrong. A dump's own encrypted data (the progress a real figure carries) is not read: a figure starts empty here even if
it was used on a console.

## Not available yet

The console's amiibo settings applet (setting a figure's nickname and owner).
