"""The game versions this port supports, keyed by the build id of the ExeFS modules.

Why: each update of Mario Tennis Fever is a different executable (other addresses), so everything tied to one build is
chosen here, from the dump itself, in one place. Adapted from mkw-recomp recomp/versions.py (MIT, commit
6de36c19aea8e8818a0b20ae403e7e72a40a162a, see THIRD_PARTY_NOTICES.md). Differences: the full build id (20 bytes) is
compared, not its first 8, and both `main` and `sdk` must agree: a copy whose `sdk` is another build than its `main`
is a mixed or damaged dump and is refused with both ids named.

Usage: from versions import detect; v = detect(source)
         source: an ExeFS folder, or any object with `.read_module(name, head=None) -> bytes | None`
                 (tools/prepare/gamesource.py gives one for a .nup).
       uv run python recomp/versions.py EXEFS_DIR   prints the version of a dump.
"""

from __future__ import annotations

import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Protocol

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nso import NsoError, build_id_of  # noqa: E402  (this folder first)


class VersionError(ValueError):
    """The ExeFS is not a supported build; the message names the build id found."""


@dataclass(frozen=True)
class Version:
    name: str  # as the game shows it: 1.1.1
    number: int  # update version of the title: 327680 (0x50000)
    title_id: str
    main_build_id: str  # NSO build id of `main`, hex
    sdk_build_id: str  # NSO build id of `sdk`, hex
    romfs_archive_size: int  # decoded bytes of RomFS file `42` (measured on the real 1.1.1 package, 06/12/2026)
    # build id of the NRO `main` loads (docs/dev/game/engine.md): every site table below has a row for it, and the
    # generator refuses an NRO of no supported version unless told to lift it without sites (recomp/gen.py)
    nro_build_id: str


VERSIONS = (
    Version(
        "1.1.1",
        327680,
        "0400D4201C6EA000",
        "104bce6874603701935eb76cb7d8b59e3ef14511",
        "32a9ac1480a6f0e9e2e8a813ae9cd73181897bb0",
        8_172_385_024,
        "250a510a934129cb38e930c9a29082b697fd76c4",
    ),
)


@dataclass(frozen=True)
class MarkedLoop:
    """A loop of one module whose passes the frame-link diagnostic observes (docs/dev/reference/frame-pipeline.md
    #frame-link). Offsets are module offsets, read from the 1.1.1 NRO's own code (numbers, no instruction words), so
    the table is checked into git like the build ids above; the generator finds the loop head and the draw edge from
    them (recomp/gen.py frame_link_sites) and the manifest reports how many loops it marked."""

    module_build_id: str  # build id of the module the offsets belong to (1.1.1's NRO: docs/dev/game/engine.md)
    counted_pass: int  # the instruction that counts a pass of the game's main loop (the step the pad is read in)
    draw_update: int  # the interval update after the draw decision: a picture exists on the way to it, or not


MARKED_LOOPS = (MarkedLoop("250a510a934129cb38e930c9a29082b697fd76c4", 0x11F974C, 0x11F98B4),)


# Adaptive scene sizing has its own early exit after video setup. These are the offsets of
# that decision and the return it already targets, relative to the verified NRO.
# doc: docs/dev/reference/vi.md#native-render-resolution
SCENE_SCALE_GATES = {"250a510a934129cb38e930c9a29082b697fd76c4": (0x11A4378, 0x11A48D4)}


# Draw skip (the runs: frame-pipeline.md#runs-of-steps-without-a-picture): the game's frame function (NRO+0x11F82A0, one
# call a 1/60 s step) records its commands every step, but submits, presents and ends the frame only while its "screen
# on" byte is set (a state the game sets at its first fade, never a per-step choice). The first offset is the point of a
# step where the submit jobs of the step before were waited for and this step's are not started yet: the runtime decides
# there whether the step shows a picture (draw_skip_point). The pair is the stretch of the frame's end a step without a
# picture passes by, (where it leaves, where it comes back): from 0x11F9784, after the frame index has advanced, to
# 0x11F98D4, the instruction after the acquire's call. What it passes by is the present and what belongs to it: the
# countdown of presents to drop, the present itself (its callback, the wait for the sync, the interval = steps since the
# last present), that count's reset (so the next present asks for the steps it covers) and the acquire of the next
# window texture (one acquired and never presented does not come back). Everything else of the frame's end runs on every
# step, because every step is recorded and submitted as a frame: the frame index, the swap of the transient pools
# (0x11D0F14: seven of the manager's and one in each render context, two buffers each, restarted at offset 0 of the
# manager's current buffer), the deferred queue (0x11F9A40) and the flip of the window index (0x11F98FC). Left out with
# the present (as before 2026-12-19), the swap let a step write its transient data over that of the step before in the
# same buffer, before the GPU had run that step's commands: what a step without a picture draws once into a texture (the
# HUD's score digits) came out with another draw's data (investigation F, frame-pipeline.md). The byte's tests that
# guard a submit (0x11F7248, 0x11F7428, 0x11FA0E0, 0x11F9334) stay the game's: a step that did not submit lost the glyph
# uploads made in it (letters missing in menus, run r9 against r11), so every step submits and the runtime decides what
# of it to replay. The tests that wait for the jobs (0x11F863C, 0x11F8724, 0x11F97DC) and the two of the frame's end
# (0x11F9760, 0x11F98FC) read the game's byte alone too. Offsets in the 1.1.1 NRO (numbers).
# doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
DRAW_SKIP_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": (0x11F8748, (0x11F9784, 0x11F98D4))}


# The game's frame limiter (read in its code): the function a step calls once (from NRO+0x11F9FC4) to sleep to its
# clock, forgiving less than a period of lateness, and the int it reads its steps a second from (through the GOT slot
# 0x17611B8; 60 in the file, no other reader found). The runtime sets that int to the step's rate (frame_limiter_step:
# 60, or N in a match at N steps a second), so with game-speed = per-frame the game's own rule paces the steps; with
# realtime the runtime's step clock paces the step instead and the function returns at its entry. Its state (the
# object's +0xF0 last tick, +0xF8 fraction) is its own; left behind, the game's next call finds itself late once and
# starts over. Offsets in the 1.1.1 NRO (numbers): (the function, the int).
# doc: docs/dev/reference/frame-pipeline.md#step-clock
FRAME_LIMITERS = {"250a510a934129cb38e930c9a29082b697fd76c4": (0x1261AB8, 0x1799A90)}


# The match's game speed (read in its code, frame-pipeline.md#step-rate): each match step the game writes how much of a
# step this one is worth, its speed byte / 64 (64 normal, lower in its own slow motion), to the float NRO+0x17995D4 that
# the ball (in whole 64ths, sub-stepping past 64) and the players read. These are the two stores of that computed value
# (0x1018FD4 in NRO+0x1018B20 at the top of the match step, 0x10DE3C0 in NRO+0x10DDE20); the runtime multiplies the
# stored value by what a step is worth at the current step rate (60 / steps a second), so the game's own slow motion
# composes with it and its speed byte, which the camera reads as "a slow-motion moment" (NRO+0x10741A8), stays the
# game's. The other stores (0.0 at a pause, 1.0 at its end and around the match, saved values put back) are the game's.
# Offsets in the 1.1.1 NRO (numbers).
# doc: docs/dev/reference/frame-pipeline.md#step-rate
STEP_SCALE_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": (0x1018FD4, 0x10DE3C0)}


# A step's length in seconds, 1/60 written in the code (read there): the two versions of a court's surroundings
# (NRO+0x11EB1A0 and 0x11EB760) move two pairs of texture offsets by their speeds x 1/60 a step, modulo 1: the shadows
# of the clouds that drift over the court. They run once a step, so at N steps a second the shadows drifted N/60 times
# too fast. These are the `fmov s9, w8` that take the constant; the runtime multiplies it by what a step is worth. The
# other 84 places with the constant turn a count of steps into seconds and are not steps of their own. Offsets in the
# 1.1.1 NRO (numbers): (the fmov, its result's register).
# doc: docs/dev/reference/frame-pipeline.md#step-counters
STEP_SECONDS_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": ((0x11EB1D4, 9), (0x11EB798, 9))}


# The frame number the shaders take as time (read there, and in the shaders): NRO+0x11D0B50 fills the constants every
# material shares, and +0xF0 is the count of frames as a float. Plants and cloth sway by the sine of 0.0356 x that
# number and the point's place, so at N steps a second they swayed N/60 times too fast. This is the `scvtf s10, s0`
# that converts the count; the runtime gives the game steps worth of time instead, with its fraction. Offsets in the
# 1.1.1 NRO (numbers): (the scvtf, its result's register).
# doc: docs/dev/reference/frame-pipeline.md#step-counters
STEP_FRAME_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": ((0x11D0C1C, 10),)}


# The volume of one sound (read in the NRO's nn::atk, audio.md#sound-groups): NRO+0x306E0 multiplies a sound's own
# volume, its sound player's and its fades, for every sound playing, each audio frame. This is its load of the
# player's volume (`ldr s1, [x8, #0x4c]`); the sound is in x19 and its number at +0x118 (stored by NRO+0x2F2F0, which
# the four allocators of sounds call; -1 when the sound ends). The runtime multiplies the loaded value by the gain of
# the sound's group. Offsets in the 1.1.1 NRO (numbers): (the load, the sound's register, the number's offset in it).
# doc: docs/dev/reference/audio.md#sound-groups
SOUND_GAIN_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": ((0x3079C, 19, 0x118),)}


# Which drawn layers keep the game's 16:9 in the middle of a wider picture (read in the function that draws a material's
# layer, NRO+0x11DA0C0): for the kinds of the match's 2D it computes a viewport of height x 16/9 around the view's
# centre, and every other kind fills the target. This is the last step of that test (`cset w23, lo`: 1 = the 16:9
# viewport); the layer is in x19 and its kind at +0x290. The runtime adds the kind of the menus when the picture is
# wider than 16:9 and leaves the game's answer alone otherwise. Offsets in the 1.1.1 NRO (numbers): (the cset, its
# register, the layer's register, the kind's offset in it, the end of the layer's draw, the GOT entry of the pointer to
# the views' object, the offset in it of how many views there are).
# doc: docs/dev/reference/vi.md#wide-pictures
LAYER_SHAPE_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": (
    (0x11DA4A0, 23, 19, 0x290, 0x11DAED0, 0x175ECB8, 0x20),)}


# The rectangle a fitted layer is centred in: the view of the player it belongs to, which is only the left half for a
# layer both share. (the load, the field: 0 x, 1 width as a float, 2 width as an integer) of the viewport (0x2F60 of
# the views' object), of the scissor (0x2FC0) and of the scissor's copy for the 3D models and the backdrops. Offsets in
# the 1.1.1 NRO (numbers).
# doc: docs/dev/reference/vi.md#wide-pictures
LAYER_RECT_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": (
    (0x11DA590, 0), (0x11DA594, 1), (0x11DA680, 0), (0x11DA6A8, 2), (0x11DA924, 0), (0x11DA944, 2))}


# Which player's view a fitted layer belongs to (1 left, 2 right), by its viewport's x: its 3D models and its backdrop
# are drawn for that view alone, so a layer both share belongs to neither (0). (the csel, its result's register).
# Offset in the 1.1.1 NRO (numbers).
# doc: docs/dev/reference/vi.md#wide-pictures
LAYER_SIDE_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": ((0x11DA78C, 27),)}


# Where the game turns a place in the world into one of its 2D's (names and prompts over a player, the marks of the
# ball): 1920 (or 1280) x the view's width x the projected x / the picture's width. Each is the load of that last
# width (`ldr sN, [xM]`, an integer converted next). In a wider picture the 2D is the middle 16:9, so the runtime gives
# the width of that part. The same sum only compared with the picture's edges (is it on the screen: 0x9CBD60,
# 0xB1BDB8, 0x10E6788, 0x111355C, 0x1245470) keeps the real width, and is not listed; nor are 0xD6F02C and 0x10F8684,
# whose use was not found. Read in every function that loads the width (GOT slot 0x175EDE8) and holds 1920 or 1280.
# Offsets in the 1.1.1 NRO (numbers).
# doc: docs/dev/reference/vi.md#wide-pictures
HUD_WIDTH_SITES: dict[str, tuple[int, ...]] = {"250a510a934129cb38e930c9a29082b697fd76c4": (
    0x9A2DA4, 0x9BFA60, 0x9D9C54, 0x9FA9A8, 0xA06A24, 0xA08F60, 0xA09194, 0xA09270, 0xA30CD0, 0xA3EEBC, 0xD206B8,
    0xD51ABC, 0xD633DC, 0xE3ABC4, 0xE3B14C, 0xE42C8C, 0xE5D5D4, 0xE5D6D0, 0xF618A8, 0xF7932C, 0x1105914, 0x1106A54,
    0x1107100, 0x11073D8, 0x1107430, 0x1107968, 0x1111B70, 0x11122D0, 0x111244C, 0x1112748, 0x1112D68, 0x11132A0,
    0x1113A04, 0x1113D9C, 0x1113F20, 0x11142C0, 0x1116E28, 0x1116EA8, 0x1116F3C, 0x1116FA8, 0x1117020, 0x11170A4,
    0x1117124, 0x111719C)}


# The 3D models inside the 2D (the talking flower beside the score): NRO+0x11D9760 works out their viewport from the
# pane's place, the layout's size and the target's size (width in s9, height in s8), around the target's centre. These
# are its two products by the target's width that are not that centre: the pane's distance from it (s1) and its width
# (s3). The runtime scales both to the middle 16:9. Offsets in the 1.1.1 NRO (numbers): (the fmul, its result's
# register, the width's, the height's).
# doc: docs/dev/reference/vi.md#wide-pictures
PANE_SCALE_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": ((0x11D980C, 1, 9, 8), (0x11D9818, 3, 9, 8))}


# The full-screen movies: NRO+0x1236610 and 0x1236CB0 bind the picture and end in a jump to the player (0xD15B00), which
# draws a rectangle over all of it. The small movies in the menus reach the player by another caller, into a texture of
# their own. (the two jumps, the register and offset of the command buffer there, the player's way out): the runtime
# records the bars and the middle's viewport at a jump and the whole viewport at the way out. Offsets in the 1.1.1 NRO
# (numbers).
# doc: docs/dev/reference/vi.md#wide-pictures
MOVIE_DRAW_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": ((0x123667C, 0x1236D1C), (1, 0xD0), 0xD15EE0)}


# The words of the 2D: NRO+0x87360 draws one text pane by the call at 0x873F0. (the call, the register that keeps the
# object with the command buffer, its offset there): in a banner's layer the runtime records the middle's viewport
# before the call and the whole one after it. Offset in the 1.1.1 NRO (numbers).
# doc: docs/dev/reference/vi.md#wide-pictures
BANNER_TEXT_SITES = {"250a510a934129cb38e930c9a29082b697fd76c4": (0x873F0, 20, 0xD0)}


# What in the match counts steps, not game time (packet G, frame-pipeline.md): above 60 steps a second a step is worth
# 60/N of a game step, so a counter the game moves once a step would run N/60 times too fast. STEP_TICK_SITES are the
# add or sub instructions of such counters: on a step that begins no game step (rt_step_tick 0, step_rate.h) the
# generator's alternative is the same instruction with immediate 0, so the counter moves once a game step; at 60 every
# step begins one and the game's instruction runs. STEP_TICK_BYPASSES are (leave, rejoin) pairs for a stretch of
# step-counting code: on such a step it is passed by. Each entry's reason is beside it. Offsets in the 1.1.1 NRO
# (numbers).
# doc: docs/dev/reference/frame-pipeline.md#step-counters
# The list is the census of packet G (frame-pipeline.md#step-counters: a dump of the match's static block, its state,
# the four players and the two balls, every step of a match at 60 and at 120: the integer fields that move by 1 a step
# and twice as often per game step at 120), with the match machine's own counters read in its code.
STEP_TICK_SITES: dict[str, tuple[int, ...]] = {"250a510a934129cb38e930c9a29082b697fd76c4": (
    # NRO+0x10187E0, the match state's step bookkeeping (beside its game time, the double +0x2F8 summed from the
    # game-speed float): the step counts +0x300 and +0x910, the countdowns +0xF78 and +0xA40, the count +0x10F8 (in
    # play) and the countdown +0xFF0
    0x1018824, 0x1018830, 0x101884C, 0x1018860, 0x1018878, 0x1018898,
    # NRO+0x104C0E0, a player's step: +0x118 (two places), the serve swing's countdown +0x100 (130 at the toss, the
    # swing at 92: packet C), +0x2E4 down and +0x2E6 up
    0x104C7AC, 0x104CAA4, 0x104D55C, 0x104FBAC, 0x1050034,
    # NRO+0x103B340, the steps in the match machine's current phase (NRO+0x3E2A168)
    0x103B37C,
    # NRO+0x103BF60, the match machine: phases 6 and 7 (NRO+0x3E2A16C, to 39 and 179 steps), 8 and 11 (NRO+0x3E2A158
    # and the countdown NRO+0x17995E0), and the counters of its later branch (NRO+0x3E2A154, the countdowns
    # NRO+0x17995DC and the one through the GOT slot 0x1760850)
    0x103C414, 0x103C494, 0x103C58C, 0x103C59C, 0x103C6F4, 0x103C704, 0x103E194, 0x103E1A4, 0x103E1D4, 0x103E2B0,
    # NRO+0x1063BC0, the match's step: the state's countdown +0x1044 and the ramp +0x1046 it starts (read as
    # min(1, v/60) and min(1, v/30): a fade over a second or half), and the players' +0x7E (up to 999 steps)
    0x1063E38, 0x1064258, 0x1064448, 0x10646AC,
    # NRO+0x11FA2E0, the game's wait of N steps (398 callers): its loop counts down once a game step
    0x11FA35C,
)}
STEP_TICK_BYPASSES: dict[str, tuple[tuple[int, int], ...]] = {"250a510a934129cb38e930c9a29082b697fd76c4": (
    # NRO+0x1018B20, the game's own slow motion (its speed byte's ramp: -8 a step under a countdown, -1 a step down to
    # 28, then 20; the way back +1 a step): from after its prologue straight to the store of the game-speed float, so
    # the ramp moves once a game step and the float is still stored (scaled) every step
    (0x1018B50, 0x1018FA8),
    # NRO+0x10164F4, the wipe between points: its "wipe1" animation shown at frame +0x1148, one frame a step (phase 10
    # lasts its 44 frames); past the frame's +1 and the call made at frame 5 (which would come twice), to the reload of
    # the frame for the end test and the picture
    (0x1016534, 0x1016574),
)}


def marked_loops(module_build_id: str) -> tuple[MarkedLoop, ...]:
    """The loops to mark in the module with this build id (empty for any other build)."""
    return tuple(m for m in MARKED_LOOPS if m.module_build_id == module_build_id)


class ExefsSource(Protocol):
    def read_module(self, name: str, head: int | None = None) -> bytes | None:
        """The module's bytes (only its first head when given), None when the ExeFS has no such file."""


class FolderExefs:
    """An ExeFS folder as an ExefsSource."""

    def __init__(self, path: Path):
        self.path = Path(path)

    def read_module(self, name: str, head: int | None = None) -> bytes | None:
        p = self.path / name
        if not p.is_file():
            return None
        with open(p, "rb") as f:
            return f.read() if head is None else f.read(head)


def module_build_ids(source: ExefsSource | Path) -> dict[str, str]:
    """{module: build id} for `main` and `sdk` of the source; a missing `main` is an error, a missing `sdk` is not
    listed (detect() reports it)."""
    if isinstance(source, (str, Path)):
        source = FolderExefs(Path(source))
    out: dict[str, str] = {}
    for name in ("main", "sdk"):
        data = source.read_module(name, 0x60)
        if data is None:
            if name == "main":
                raise VersionError("the ExeFS has no `main`: this is not a game dump (or the wrong folder)")
            continue
        try:
            out[name] = build_id_of(data[:0x60], f"exefs/{name}")
        except NsoError as e:
            raise VersionError(str(e)) from None
    return out


def detect(source: ExefsSource | Path) -> Version:
    """The supported version of an ExeFS, or VersionError naming the build ids found."""
    ids = module_build_ids(source)
    main_id, sdk_id = ids["main"], ids.get("sdk")
    names = ", ".join(v.name for v in VERSIONS)
    for v in VERSIONS:
        if v.main_build_id == main_id:
            if sdk_id is None:
                raise VersionError(f"exefs/sdk is missing: a {v.name} copy has it (main build id {main_id})")
            if v.sdk_build_id != sdk_id:
                raise VersionError(
                    f"exefs/main is {v.name} (build id {main_id}) but exefs/sdk has build id {sdk_id}, "
                    f"{v.name}'s is {v.sdk_build_id}: mixed or damaged files"
                )
            return v
    raise VersionError(
        f"exefs/main has build id {main_id}, which is not a supported version of Mario Tennis Fever "
        f"(supported: {names}); only these builds are supported"
    )


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__.split("\n\n")[-1], file=sys.stderr)
        raise SystemExit(2)
    try:
        v = detect(Path(sys.argv[1]))
    except VersionError as e:
        print(f"versions: {e}", file=sys.stderr)
        raise SystemExit(1) from None
    print(f"Mario Tennis Fever {v.name} (update {v.number}, title {v.title_id})")
