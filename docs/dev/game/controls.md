# The game's controls and vibration

What each button does in a match of Mario Tennis Fever 1.1.1, the code that reads it, and when the game vibrates a
controller. Read in the game's code on 2026-12-30, without running it (facts only; "How this was read" below).
Addresses are offsets in the NRO (build id `250a510a934129cb38e930c9a29082b697fd76c4`). The match itself: `match.md`.

Certainty is marked: **read** (the code says it), **inferred** (the code fits it, a run has not confirmed it),
**measured** (seen in the match of 2026-12-30, `match.md#measured-in-a-match`).

## From the controller to the player

| Step | Where | What it does |
|---|---|---|
| 1 | `0x123B4A0`, `0x123CBE0` | once a step, called from the frame function `0x11F82A0`: reads every npad and keeps a snapshot of each (held buttons, buttons pressed this step, sticks, style) |
| 2 | `0x1063318` | once a step of the match, for each player: copies the snapshot of the player's pad, or asks the computer player for its buttons (`0x10A6780`) |
| 3 | the player's `+0x90`, `+0x98` | held buttons and buttons pressed this step, as the console numbers them (A 0, B 1, X 2, Y 3, L 6, R 7, ZL 8, ZR 9); the left stick at `+0xA8` and `+0xA9`, full at 44; the directional buttons are added to the stick |
| 4 | `0x1067800` | turns the pressed buttons into a shot, through the player's button map |

The sticks and buttons a match uses are therefore those of step 1 of the same step (**read**).

**Measured**: the person's `+0x90` and `+0x98` had bit 0 for A, 1 for B, 3 for Y, 8 for ZL and 9 for ZR, the bits
of the pad record a few steps before in the two records' numbering (the lag was not broken down); bits 16 to 19 follow
the left stick's direction. The computer's entry gets buttons too (held on 573
steps of the run).

## The button map

`0x10400B8` builds one map a player (the pointers are at `0x3E2C470`, 8 bytes a player slot): a list of actions, each
with the mask of the buttons that do it.

| Action | Usual button | What it does |
|---|---|---|
| 0 | A | topspin |
| 1 | B | slice |
| 2 | Y (or A and B together) | flat |
| 4 | X | the Fever Racket's shot; before a serve, changes the racket when the player has more than one |
| 5 | none | a special shot, only with special content |
| 6 | none (A then B does it) | lob |
| 7 | none (B then A does it) | drop shot |
| 8, 9 | none | two orders to a computer partner in doubles |
| 10 | none | cancels the charge |

Pressing the same shot button a second time makes the strong version of the shot. Any shot button tosses the ball and
hits it on a serve (`0x1069680`). (**Read**; the names of the shots come from the types they set, `match.md`.)

**Measured**: the shot asked for (the player's `+0xD0`) was 1, 2 and 3 for A, B and Y, 4 and 5 for the lob and the
drop shot, 32, 33 and 34 for a serve by A, B and Y, and 35 for a reach (`match.md`); the second press set the player's
`+0xE8` and gave the strong types. Not played in that run: X, A and B together, A then B, B then A, a cancel.

### L, R, ZL and ZR

**With the game's default settings, L, R, ZL and ZR do nothing in a match** (**read**). The game's own options have one
choice for each of the four (none, lob, drop shot, cancel the charge, partner order 1, partner order 2), kept in the
game's settings at `+0x825` to `+0x828` (L, R, ZL, ZR; `0xFF` is none, which `0x930D90` writes in a new save; the
options screen is `0xC5ADE0`). The map adds the button to the action chosen. In a match the four choices are at
`0x3E4BFC4` to `0x3E4BFC7`, plus `0x1C` a player slot.

**Measured** with ZL set to the lob and ZR to the drop shot in the game's options: the first slot's four bytes were
`0xFF`, `0xFF`, 6, 7 from the step the match's rules were filled (the other slots `0xFF` four times); ZL asked for
shot 4 and ZR for shot 5, and the ball took the types 4 and 5 (12 hits) or, with a full charge, 0x1C and 0x1D (8
hits). The numbers 8, 9 and 10 were not tried.

Exceptions: with the motion controls, L and R do the same as X; some screens before and after a point accept ZL to go
on (`0x103FF00`); special content gives ZL and ZR the special shot, in two directions.

### Motion controls

A nonzero `+0xBC5` of the player is the motion mode. The buttons are then masked and `0x10605E0` recognises the swing
from the sensors; in the button mode that function returns at once (**read**).

## Vibration

Every vibration of the game goes through `0x123DA2C`: a file of the game's vibration set (their list is at
`0x3ED06B8`), a volume, a pan and a pad number, played by the SDK's `nn::hid::VibrationPlayer`.

In a match nearly all come from `0x1040200`, called with the player and a type from 1 to 5. It plays nothing during a
replay or for a computer player (**read**), or when bit 11 of `0x3E4C514` is off, which is the game's own Vibration
option (**inferred**; the bit was on through the measured match, the game's Vibration left as it comes). It has eight
calls:

| Called from | When | Type |
|---|---|---|
| `0x1077680` (two calls) | the player takes damage (hazards, effects, being hit by the ball); again, stronger, when the energy runs out | the damage's, then 2 |
| `0x107A480` | the energy drains: every 45 steps | 1 |
| `0x108A6C0`, at `0x108ABF8` | the player returns a Fever Shot before it bounces | 3 |
| `0x108A6C0`, at `0x108CFB0` | the player hits a strong flat shot in an ordinary match, under conditions on the ball's place that were read only in part | 3 |
| `0x1049620`, `0xD622C0`, `0xDE4360` | a stage's or a boss's own events | 4 |

The other calls to the player of files are the stages', the bosses' and the menus' (`0xF25740`, `0xF398E0`, `0xD54674`,
`0xF7E8E4`, `0xF6EF60`, `0xF6F4C0`, `0xF7DCEC`, `0xF876DC`, `0xF8AC60`, `0x11BE600`).

So **an ordinary hit, a charge, a serve and a point have no vibration in the game**. It is not lost on the way: the
code that hits the ball has no call for them. The measurement agrees: 706 of 72,974 values not neutral in play
(`../reference/input.md#hd-rumbles-page`).

The pad of a player is the signed byte `+0xB25` (-1: none; `0x1040200` then uses pad 0, but only after it has left the
computer players out).

## How this was read

The NRO of the project's own capture (`../reference/nro-capture.md`), disassembled, and decompiled from `0x940000` to
`0x12C0000`. The way in was the import of `nn::hid::GetNpadState` for the buttons and of
`nn::hid::VibrationPlayer::Play` for the vibration, then each caller. To repeat it: look for those two names in the
NRO's imports and follow the callers; the addresses above are the stops on the way.

## Known problems

- Checked in a running match: only what is marked **measured** (one person, singles, no Fever Racket). That run sent
  61,762 vibration values, 1,216 not neutral, up to 0.15 in amplitude, 54 to 320 Hz, and has no time for each: which of
  them came in play, and whether any came with the person's six strong flat shots (`0x108CFB0`), is not known.
- The two partner orders were not told apart (one of them probably sends the partner to the net).
- The names of the vibration files are not known, only their numbers (6, 0x1F, 0x24, 0x33, 0x35, 0x37).
- The exact conditions of the vibration at `0x108CFB0`.
