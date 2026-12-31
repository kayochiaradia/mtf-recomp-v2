# The match: players, ball, shots and points

Where Mario Tennis Fever 1.1.1 keeps a match, and where it decides a hit, a charge, a Fever Shot, damage and a point.
Read in the game's code on 2026-12-30, without running it (facts only; "How this was read" below). Addresses are offsets
in the NRO (build id `250a510a934129cb38e930c9a29082b697fd76c4`). Buttons and vibration: `controls.md`.

Certainty is marked: **read** (the code says it), **inferred** (the code fits it, a run has not confirmed it),
**measured** (seen in the run of "Measured in a match" below). The match's
speed, its counters and what they do above 60 steps a second: `../reference/frame-pipeline.md#step-counters`.

## Where it is

| What | Where |
|---|---|
| The match's state | `0x3E4A830`, static |
| The rules of the match (kind, mode, stage, options) | `0x3E4BCB8`, static; the kind at `+0x848` (0x14 is an ordinary match), the stage at `+0x870` |
| The players | `0x3E4C890`, static, `0xE30` bytes each, up to 8 |
| The balls | a list of pointers at `0x3E4C870` |
| One step of the match | `0x1063BC0`; in it, a player's input is `0x1063318`, a player's shots and timers `0x1067800`, an ordinary ball's step `0x10855C0` (virtual) with its movement `0x1081B40` |

`0x1063BC0` is called by the match's machine (`0x103BF60`), by its update (`0x103B4C0`) and by three special modes. It
runs again during a replay, which is a simulation and not a recording
(`../reference/frame-pipeline.md#replays`): **everything below happens a second time in a replay**. The byte
`0x3E4B805` is 1 while the point is simulated again (the phases are [below](#a-point)).

## A player

| Offset | What |
|---|---|
| `+0x10` to `+0x18`, `+0x20` to `+0x28` | place and velocity |
| `+0x74` | serving: 0 prepares, 1 ready, 2 the ball is tossed; 3 from the serve's swing on, and for the receiver (**measured**) |
| `+0x90`, `+0x98` | buttons held, buttons pressed this step |
| `+0xD0` | the shot asked for |
| `+0xDC` | the swing: 0 none, 1 charging, 2 swinging (**measured**) |
| `+0xE0` | the charge, a float in steps, while `+0xDC` is 1; it goes on counting through the swing and may jump at the contact, so the charge of a shot is its value at the step `+0xDC` becomes 2 (**measured**) |
| `+0xE8`, `+0xEA` | 1: the strong version was asked for; 1: the charge is full |
| `+0x238` | not 0: jumping or aiming a Fever Shot |
| `+0x3B0`, `+0x3B4` | steps left to the next Fever charge; charges ready, 0 to 2 |
| `+0x444`, `+0x450`, `+0x454` | energy, knocked-out state, steps out |
| `+0x478` | 1: the computer plays |
| `+0x479` | 1: automatic movement (**inferred**) |
| `+0x480` | the racket's number |
| `+0xB18`, `+0xB20`, `+0xB23`, `+0xB25` | character, slot, team, pad (-1: none) |

A player keeps two pointers to itself, one to read (`+0xC38`) and one to write (`+0xC40`).

An entry no player of the match uses keeps `+0xB25` and `+0x478` at 0, as the first person's entry has them: the two
bytes alone do not say that an entry plays (**measured**, the third and fourth entries of a singles match).

## A shot

1. **The charge.** `0x1062D24` starts it (`+0xDC` = 1). Each step adds the player's own speed (`+0x390`, 1 as a rule) to
   `+0xE0`. It is full at 20 or 40 steps, by where the ball falls and by the character (`0x10693B0`); at `0x1068258`
   `+0xEA` becomes 1 and a sound plays. `0x107C780` cancels it. (**Measured**: 1 a step at 60 steps a second; `+0xEA`
   set on the very step `+0xE0` reaches 20, nine times, or 40, twice; the same button gave 20 on one shot and 40 on
   another. No field of the player holding the 20 or the 40 was found. A cancel was not played.)
2. **The swing.** `0x1062EA8`: `+0xDC` = 2. A button pressed with the ball already near goes there at once or after a
   few steps of charge; the swing lasts 19 to 29 steps (54 and 59 on two reaches), 67 for a reach that hits nothing
   (**measured**).
3. **The contact.** `0x108A6C0`, called with the ball and the player who hits it, once for each hit: ordinary shots,
   serves and Fever Shots, of people and of the computer. A swing that misses does not call it. The only caller is the
   ball's step, `0x10855C0`. (**Read**.)

What the ball has after the contact: the type of shot (`+0xFC`), the racket's number for a Fever Shot or -1 (`+0x100`),
the bounces since the hit (`+0x34`), the hits of the rally (`+0x140`), the velocity (`+0x20`; its length times 216 is
the speed in km/h that the game shows), the player who hit it (`+0x118`, a byte: the player's index; the byte after
it is the other player, **measured** in singles).

**Measured**: `+0x140` went up by exactly 1 on each of the 95 hits of the run (46 of the person, 49 of the computer),
the hitter's byte alternating; the swings that touched nothing (7) did not count. It goes back to 0 with a new point and
back by 2 or 3 when a replay starts. On the step the count moves the velocity is already the shot's: 48 to 170 km/h by
the rule above.

Types: 1 topspin, 2 slice, 3 flat, 4 lob, 5 drop shot; 6 to 8 the strong versions of the first three; 9 to 11 those of
the motion controls; 0x1C and 0x1D the charged lob and drop shot; 0x1E, 0x1F and 0x2A smashes; 0x20 to 0x22 the serve
(topspin, slice, flat).

| Type | Seen (**measured**; hits of the person and of the computer) |
|---|---|
| 1; 6, 7, 8 | topspin once (the computer's); the strong topspin, slice and flat (the button twice), 7 hits: all after a bounce |
| 0xC, 0xD; 0x10, 0x12 | the same shots hit before the ball bounces (a volley): 0xC and 0xD plain (the slice button gave 0xD), 0x10 and 0x12 strong (the topspin and the flat button twice); 11 hits, none after a bounce. 0xE and 0x11 were not seen (**inferred**: the flat and the strong slice of this family) |
| 4, 5 | lob and drop shot, 37 hits, by ZL and ZR set to them in the game's options (`controls.md`) and by the computer |
| 0x1C, 0x1D | the same with a full charge (`+0xEA` at 1), 8 hits |
| 0x1E | the flat button under a high ball (1.9 to 2.4 up): a smash, 11 hits, the fastest of the run (117 to 170 km/h) |
| 0x20, 0x21, 0x22 | the serve by the topspin, slice and flat button, 7 hits |
| 0x26, 0x27, 0x28 | a reach: the person's shot asked for (`+0xD0`) is 35 whatever the button, the swing starts at once, and the ball leaves slowly whatever the charge (58, 54 to 57, 72 to 80 km/h); 13 hits (**measured**; that it is the stretch for a ball too far is **inferred**) |

Not seen in that run: 2, 3, 9 to 11, 0xE, 0x11, 0x1F, 0x2A, and any Fever Shot (the ball's `+0x100` was -1 on every
hit).

**The serve** is `0x1069680`. The byte `0x3E4B7FF` rates its timing: 2 the best, 1 good, 0 the rest. It is not 0 only
from the step the serve's swing starts to the step before the contact (8 steps): on the step the hit is counted it is 0
again (**measured**, 7 serves: 2 three times, 1 four times; the 2 came with 22 or 23 steps between the toss and the
swing, the 1 with 18, 25 and 27).

## The Fever Racket

| Event | Where |
|---|---|
| A charge is gained: 1800 steps of play each, counted 1 or 0.7 a step (30 or 43 s) | `0x107623C` |
| A charge is spent | `0x10760DC` |
| The Fever Shot starts: the jump, then the aim | `0x10674EC` |
| It is given up or broken | `0x10673E0` |
| It is hit | `0x108A6C0`, with a racket's number at the ball's `+0x100` |

A match without Fever Rackets has the byte `0x3E4B811` at 0.

## Damage and effects

`0x1077680` takes energy from a player (energy goes from 10000 to -2000) and sends them out when it reaches 0. The
effects (slipping, stunned, slowed, shrunk, burning, pushed by the ball) have a function each between `0x1077370` and
`0x10798B0`, and a time each in the player, counted down in `0x1067800`. `0x10767BC` answers whether the player can act.
Which function is which effect on the screen is **inferred** from its numbers for most of them.

## A point

`0x1036EA0` is the point decided, with the winner's index and the ball; `0x1085000` calls it when the ball is dead. The
bits of the ball's `+0x132` say why. Read in the code (2026-12-30; `0x1036EA0` tests them in the order let, fault, body,
net, out):

| Bit | Why |
|---|---|
| 0x0001 to 0x0004 | out: past a line, or more than 12 m up |
| 0x0008 | it hit something of the court (**inferred**) |
| 0x0010, 0x0020 | a serve outside its box |
| 0x0080 | the point ends without a banner |
| 0x0100 | it came down on the side of who hit it |
| 0x0200 | the same after the net |
| 0x0400 | let: the serve again |
| 0x0800 | a fault; the second one (`0x3E4A8E2` = 1) is the point |
| 0x1000 | the second bounce |
| 0x2000 | the ball hit a player |
| 0x4000 | a serve hit before its bounce (**inferred**) |

The match's phase is at `0x3E4B858`, set by `0x1039B20`:

| Phase | What (names inferred from what each does) |
|---|---|
| 0 to 3 | the start and the players' presentation |
| 4 | the rally, the serve included |
| 5 | the rally is over |
| 6 to 9 | a replay, the change of ends (**inferred**; not seen in the measured match) |
| 6 to 9 | read, not met: 8 a replay too; 7 and 9 a wait and the celebration, no replay |
| 10, 11 | between points: 10 the wipe, 11 the replay of the point (**measured**) |
| 0xC to 0x12 | between games (13, 0xD) and the end of the match |
| 0x13 (19) | leaving, or another scene of the match |

**Measured** (seven points of a singles match): 0x13 for the 262 steps before the first point; then, each point, 3
(one step; 78 before the first point and 85 after the change of ends), 4 (from before the toss to the last step of the
rally), 5 (90 to 102 steps), 10 (44 steps, the wipe), 11 (30 to 49 steps) and 0 for one step. The change of ends put
2 (36 steps) between 0 and 3. **The replay of the point is phase 11**: `0x3E4B805` was 1 on every step of phase 11 and 0 on every other step
of the run. Read in the code (2026-12-30): one function sets it (`0x10DEBE0`) and one clears it (`0x10DFF80`), both from
the match's machine; it is 1 in phases 11 and 8, and in 6 when that follows 11, and 0 in 7, 9 and 10. On its first step the ball's count of hits goes back by 2 or 3 and the players' swings run again; one hit
of the rally was counted again inside it (same type, same speed, same player). Phases 6 to 9 did not come up.

## The two lists of events

The game itself tells two objects about what happens, each through one virtual function an event:

- `0x1799528`: the hit (`+0x40`), the serve's rating (`+0x60`), a burning zone (`+0x78`), the effects (`+0x80` to
  `+0xC0`), a full Fever gauge (`+0xE0`), a player sent out (`+0xF8`), the ball dead (`+0x100`).
- `0x3E4B938`, the display: the serve (`+0x58`, `+0x60`), the speed of a shot (`+0x68`), the Fever gauge changed
  (`+0x70`), the point (`+0xA0`, `+0xB8`, `+0xD0`).

They are the shortest catalogue of what the game considers an event (**read**; the meaning of each is from its callers).

## How this was read

As in `controls.md`. The players' array and the match's state were already known from measurements
(`../reference/frame-pipeline.md#step-counters`); the rest follows from the code that turns a button into a shot
(`0x1067800`) and from the callers of the functions that vibrate and that play sounds.

## Measured in a match

2026-12-30, commit b06777d with the day's uncommitted work, Windows 11, GeForce RTX 5080 (driver 621.47), Vulkan, 60
steps a second: a singles match of the person (one DualSense) against the computer, kind 0x14, mode 0, without Fever
Rackets (`0x3E4B811` at 0), seven points, 9,633 steps. The players, the match's state, its rules and the first ball
were written every step (`MTF_DIAG_DUMP`, `../reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture`)
with the pad the game read (`MTF_DIAG_PAD_RECORD`); the figures above marked **measured** are counts over that record.
The record and the scripts that count it stay in `build/` (they hold the game's memory). What it means for the port's
own vibration: `notes/plano-44-vibracao-dos-golpes.md`.

## Known problems

- Checked in one running match only, and only what is marked **measured**: no Fever Racket (gauge, Fever Shot, the
  ball's `+0x100`), no cancelled charge, no damage or effect, no doubles, no second person, no replay other than phase
  11, no special mode, nothing above 60 steps a second.
- The first ball of the list was the only one looked at.
- The names of the rackets behind their numbers, and of the effects behind their functions.
- The names of the phases 6 to 9.
- Online play: whether a step is ever run twice there was not looked at.
