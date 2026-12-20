"""The step runner's codes, in one table: every error and warning it can report, what it means, what the player
should do, and the runner's exit code for it.

Why: three front ends (the setup window, the RecompLauncher's lines, the command line) word the same failure; they
key on a stable code and the structured fields of the event, never on the English text. A test holds this table to
the codes the runner's sources raise and to the table of docs/dev/reference/setup-events.md, so a code is never
raised without a row, a row is never dead, and the page never disagrees.
doc: docs/dev/reference/setup-events.md#the-codes

Usage: raise SetupError("copy-moved", "text", path=...); a step's warning: ctx.warn("memory-low", "text", ...).
"""

from __future__ import annotations

from dataclasses import dataclass

# Exit codes of the runner (docs/dev/reference/setup-events.md#exit-codes). Past the runtime's (0-5, 70-84) and the
# launcher's (100-102), and under 128 (a POSIX run ended by a signal is 128 + its number).
# doc: docs/dev/reference/setup-events.md#exit-codes
EXIT_OK = 0           # prepared, or everything was already current
EXIT_NEEDED = 120     # --status: something must be prepared (nothing was done)
EXIT_FAILED = 121     # a step failed, or the machine cannot prepare the game
EXIT_WRONG_INPUT = 122  # the player's copy was refused
EXIT_IN_USE = 123     # the game or another preparation is running in this installation
EXIT_CANCELLED = 124  # stopped by Ctrl+C, Ctrl+Break, SIGTERM or the cancel file
EXIT_USAGE = 125      # an option or a folder given to the runner is not usable
EXIT_CODES = (EXIT_OK, EXIT_NEEDED, EXIT_FAILED, EXIT_WRONG_INPUT, EXIT_IN_USE, EXIT_CANCELLED, EXIT_USAGE)


@dataclass(frozen=True)
class Code:
    code: str
    kind: str      # error | warning
    exit: int      # the runner's exit code when this error ends the run (0 for a warning)
    meaning: str
    action: str    # what the player should do


def _e(code: str, exit_code: int, meaning: str, action: str) -> Code:
    return Code(code, "error", exit_code, meaning, action)


def _w(code: str, meaning: str, action: str) -> Code:
    return Code(code, "warning", 0, meaning, action)


F, W = EXIT_FAILED, EXIT_WRONG_INPUT
# doc: docs/dev/reference/setup-events.md#the-codes
TABLE: tuple[Code, ...] = (
    _e("bad-option", EXIT_USAGE, "an option or a folder given to the runner is not usable (the text says which)",
       "correct the command line; a player's setup program passes it, so report this as a bug"),
    _e("in-use", EXIT_IN_USE, "the game is running from this installation, or another preparation of it is",
       "close the game (or wait for the other preparation to end) and start the preparation again"),
    _e("cpu-level", F, "this processor lacks a feature of the x86-64-v3 level the game is built for",
       "play on a PC whose processor has AVX2 (Intel Core from 2013, AMD from 2015, every Ryzen)"),
    _e("folder-not-writable", F, "the installation folder or the data folder cannot be written",
       "install in a folder your user may write to (on Windows not under Program Files)"),
    _e("path-too-long", F, "the data folder's path is too long for the files the preparation writes",
       "install in a folder with a shorter path, closer to the drive's root"),
    _e("disk-space", F, "the drive of the data folder has less free space than the steps still to run need",
       "free the space the event names on that drive, or install on another drive"),
    _e("tool-missing", F, "a tool the steps need is not where the installation keeps it",
       "install again from the release package; a developer sets the override the event names"),
    _e("copy-not-found", W, "no game copy was given, or the path holds no .nup package or dump folder",
       "give your decrypted copy of the game: a .nup package, or a folder with exefs/ and romfs/"),
    _e("copy-encrypted", W, "the copy is an encrypted package (.nsp, .xci, .nca, .nsz, .xcz)",
       "make a decrypted copy (.nup or a folder) with your own console's tools; this project never takes keys"),
    _e("copy-wrong-game", W, "the copy is another game", "give a copy of Mario Tennis Fever"),
    _e("copy-wrong-version", W, "the copy is a version of the game this release does not prepare",
       "update the copy to the version the text names (with its update), or use the release made for yours"),
    _e("copy-incomplete", W, "the copy lacks files the game needs", "make the copy again from your console"),
    _e("copy-damaged", W, "a file of the copy does not read back as its package says", "make the copy again"),
    _e("copy-moved", W, "the copy the last preparation used is no longer at its path (the game reads it in place)",
       "put the copy back where it was, or give its new place"),
    _e("extract-failed", F, "the game's programs could not be written from the copy", "see the log; try again"),
    _e("romfs-failed", F, "the index of the game's data could not be made", "see the log; try again"),
    _e("lift-failed", F, "the game's code could not be translated to C", "report it with the log: it is a bug"),
    _e("compile-failed", F, "the game's C did not compile", "report it with the log: it is a bug"),
    _e("link-failed", F, "the game's program could not be linked", "report it with the log: it is a bug"),
    _e("probe-failed", F, "the program's NVN probe could not write the driver's tables",
       "report it with the log: it is a bug"),
    _e("capture-failed", F, "the boot that captures the game's NRO did not capture it",
       "report it with the log: it is a bug"),
    _e("shaders-extract-failed", F, "the game's shaders could not be read from its data", "see the log; try again"),
    _e("translate-failed", F, "the shader translator could not run", "see the log; try again"),
    _e("pack-failed", F, "the shader pack could not be written", "see the log; try again"),
    _e("graphics-failed", F, "the graphics preparation or cache write failed",
       "check free space and the driver log, then retry"),
    _e("finish-failed", F, "the prepared game could not be put in place", "see the log; try again"),
    _e("step-crashed", F, "a step stopped without a result (a bug, or the system ended it)",
       "report it with the log; starting the preparation again resumes it"),
    _e("cancelled", EXIT_CANCELLED, "the preparation was stopped before it ended",
       "start it again: it resumes at the step that was running"),
    _w("vendor-http", "The server refused the request, range or redirect",
       "retry later or update setup"),
    _w("vendor-network", "The connection could not be made or was interrupted",
       "check the connection and retry"),
    _w("vendor-size", "The received byte count differs from the pin",
       "retry with a fresh download"),
    _w("vendor-hash", "The received bytes differ from the pinned SHA-256",
       "retry or report the pin to the project"),
    _w("vendor-license", "The requested engine needs licence acceptance for this pin",
       "review the pinned licence and opt in to download"),
    _w("vendor-space", "The install drive has too little space",
       "free space on the install drive and retry"),
    _w("vendor-destination", "Setup could not write or safely access a vendor path",
       "check install permissions and retry"),
    _w("vendor-foreign", "Setup kept a file placed or changed by the player",
       "move it aside to install the pinned version"),
    _w("vendor-unavailable", "The vendor publishes no runtime for this platform at this pin",
       "choose another upscaler"),
    _w("vendor-metadata", "The vendor manifest or setup receipt is invalid",
       "repair setup, or back up and reset the damaged setup state"),
    _w("vendor-step", "Optional setup stopped before it could finish",
       "retry setup or report the failure with the log"),
    _w("vulkan-missing", "no Vulkan 1.3 graphics device was found; the preparation goes on but the game will not start",
       "update the graphics driver"),
    _w("graphics-incomplete", "the graphics driver could not prepare every entry on this PC",
       "check the graphics log and update the driver, then run preparation again"),
    _w("memory-low", "free memory allows fewer shader translators than processors: the step is slower",
       "close other programs to make it faster"),
    _w("copy-changed", "the copy at the recorded path changed since the last preparation: it is prepared again",
       "nothing"),
    _w("state-reset", "the preparation's state file could not be read: every step is checked again", "nothing"),
    _w("shaders-untranslated", "some of the game's shaders have no translation: their draws are skipped",
       "nothing; the count is reported to the project"),
)
BY_CODE: dict[str, Code] = {c.code: c for c in TABLE}

# gamesource.GameSourceError's stable codes (tools/prepare/gamesource.py) as the runner's
COPY_CODES: dict[str, str] = {
    "nogame": "copy-not-found", "encrypted": "copy-encrypted", "wronggame": "copy-wrong-game",
    "wrongversion": "copy-wrong-version", "incomplete": "copy-incomplete", "damaged": "copy-damaged",
}  # fmt: skip


class SetupError(Exception):
    """A failure with its code (a row of TABLE), an English text and the fields a front end words it with."""

    def __init__(self, code: str, text: str, **fields: object):
        if code not in BY_CODE or BY_CODE[code].kind != "error":
            raise ValueError(f"{code!r} is not an error code of tools/setup/codes.py")
        super().__init__(text)
        self.code = code
        self.text = text
        self.fields = fields

    @property
    def exit(self) -> int:
        return BY_CODE[self.code].exit


def is_wrong_input(code: str) -> bool:
    return BY_CODE[code].exit == EXIT_WRONG_INPUT
