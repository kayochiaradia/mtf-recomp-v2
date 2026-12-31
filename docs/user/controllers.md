# Controllers

Up to four players, each with any controller: a gamepad, a pair of Joy-Cons, one Joy-Con, or the keyboard. Plug a
controller in (or connect it by Bluetooth) at any time: it becomes the next player, as on the console. Unplug it and
its player is gone until it comes back. The game only reads your controllers while its window is in front.

Nothing needs installing: the game carries what it needs (`SDL3.dll`, `libusb-1.0.dll` and `renhdrum.dll` beside it
on Windows; a Switch 2 controller may need one more step, [below](#notes-per-family)). What was tried on real
controllers so far is in `docs/tested/README.md`.

## Controller families

| Controller | Shown to the game as | Motion (gyro) | Vibration | Player light |
|---|---|---|---|---|
| Nintendo Switch Pro Controller | Pro Controller | yes | HD rumble | yes |
| Nintendo Switch 2 Pro Controller | Pro Controller | yes | HD rumble | yes |
| Joy-Con pair (left and right together) | a Joy-Con pair | yes, both | rumble | yes |
| one Joy-Con (left or right) | half a pair, or one Joy-Con held sideways when the game asks for that | yes | rumble | yes |
| Joy-Con 2 | as Joy-Cons | yes | rumble; HD rumble by Bluetooth | yes |
| DualSense, DualSense Edge (PlayStation 5) | Pro Controller | yes | HD rumble (haptics) | light bar |
| DualShock 4 (PlayStation 4) | Pro Controller | yes | rumble | light bar |
| DualShock 3 (PlayStation 3) | Pro Controller | no | rumble | yes |
| Xbox One, Xbox Series | Pro Controller | no | HD rumble (Xbox One S), rumble | no (the Xbox ring is Windows') |
| Xbox 360 | Pro Controller | no | rumble | no |
| Steam Deck, Steam Controller | Pro Controller | as Steam gives it | rumble | no |
| any other gamepad | Pro Controller | if it has one | if it has motors | if it has them |
| the keyboard | Pro Controller | no | no | no |

"Pro Controller" means the game sees the console's ordinary controller: two sticks, A B X Y, L R ZL ZR, + and -,
the d-pad. A controller without a gyro can still play: the game gets no motion from it, as from a console controller
without one.

The table says what each family can do; whether it was tried on a real controller is in `docs/tested/README.md`.

### Notes per family

- Switch Pro Controller, Joy-Cons: by USB or Bluetooth. Two Joy-Cons connected together are one player (a pair);
  in two-player modes where the game asks for it, a pair splits into two players with one Joy-Con each, held
  sideways, and the console's player-light order is kept.
- Switch 2 controllers (Pro Controller 2, Joy-Con 2, the Switch 2 GameCube controller): by Bluetooth, see
  [Switch 2 controllers by Bluetooth](#switch-2-controllers-by-bluetooth) (not the GameCube one). By USB cable the
  gamepad library the game uses (SDL 3.4.22) reads them through `libusb-1.0.dll`, which comes with the game, and that needs Windows' WinUSB driver on the
  controller. Whether Windows sets that driver up by itself when the controller is plugged in is not known yet: no
  Switch 2 controller has been tried with this version. If the game does not see it, or sees it only as a generic
  gamepad (which then plays with the fallback layout, [Other gamepads](#other-gamepads)), it is this; please report
  what `--list-controllers` shows. The game installs no driver. Leaving `libusb-1.0.dll` out only turns this off.
- DualShock 3 on Windows: Windows has no driver that makes it a gamepad. It works with the driver you already have:
  Sony's (from PlayStation Now or PS Remote Play) or DsHidMini in its SDF, SXS, DS4Windows or XInput mode (each mode
  makes it look like what it names). Without one of them the controller is not seen, and the game behaves as a
  console with that controller off. The game does not install a driver. On Linux the system's driver handles it.
- Xbox controllers: through Windows' own driver (XInput); no gyro.
- Steam Deck and Steam: when the game runs from Steam with Steam Input on, Steam hands the game its own virtual
  gamepad (an Xbox-style one) instead of your controller; what reaches the game is what Steam Input sends. Turn Steam
  Input off for the game to have your controller itself (motion, HD rumble). Started outside Steam, the game sees your
  controller itself even with Steam open; it never sees both (and never plays HD rumble on Steam's virtual one).
- Linux: the system must let your user read the controller (the udev rules most distributions and Steam install);
  the game uses the system's SDL3 (`libSDL3.so.0`, 3.2 or later).

## Players

The first controller is player 1, the next player 2, and so on (up to 4 in this game). The keyboard joins player 1:
its keys work together with player 1's controller, or it is player 1's controller when no other is connected.
`--keyboard own` makes it a player of its own; `--keyboard off` leaves it out.

When the game needs controllers (a controller went away during a match, or a mode needs more players than are
connected) it shows the Controllers screen over the game, as the console does: each player's card says which
controller is on it. An empty numbered slot means the game is waiting for that player. Press a button on a controller to join; press A when everyone is in (Done stays grey until enough
players are), or B to cancel, which the game takes as the console's cancel (a match ends, for example). While that
screen is up the game itself reads no controller.

### Change the order during play

Open **Settings** with F1 or press Plus and Minus together on one controller. Go to **Controls > Players**.
Under **Current session**, move a stick to light up the matching player number. Select the controller with A,
Enter or a click. Then select another player to swap, or an available place to move there. B or Esc cancels.
If someone disconnects while you choose, select the controller again.

A controller with a stable identity keeps the new place when it reconnects in this session. The keyboard that
shares player 1 stays there. The game manages split Joy-Cons and pairing while its controller screen is open.
The **After a restart** rows below the current players control the saved assignments.

## Choosing who plays

To give a player a particular controller, whatever order they connect in:

1. Run `mtf-recomp --list-controllers`. Each line starts with a controller's identity, then its kind and name:

   ```
   keyboard	Keyboard	Keyboard	no	none	unknown	wired
   054c:0ce6:s=a0-ab-51-01-02-03	DualSense	DualSense Wireless Controller	yes	hd	80	wireless
   ```

2. Start the game with the identity for that player: `--player1 054c:0ce6:s=a0-ab-51-01-02-03 --player2 keyboard`.
   Each of `--player1` to `--player4` takes `auto` (the order of connection, the default), `none` (nobody on that
   player), `keyboard`, or an identity.

That controller is then that player whenever it is connected: unplug it or let it sleep, and it comes back to its
player. Another controller connecting meanwhile does not take its place.

If a chosen controller is not connected when the game starts, the log says so and that player is filled in the usual
order until it connects. One controller cannot be two players: the game refuses to start and says which options to
change.

How lasting an identity is depends on the controller: PlayStation and Nintendo controllers report a serial number,
which keeps the identity across restarts, cables and Bluetooth. Others keep it while they stay on the same USB port
(Windows). An Xbox controller, or any controller on Linux without a serial number, is numbered among identical ones
(`...:n=1`, `n=2`) in the order they connect: with one of a model that is always `n=1`.

## Realistic mode

On the console this mode takes one Joy-Con, held upright like a racket. Here a controller with a gyro plays it too (a
DualSense, a DualShock 4, a Switch Pro Controller): the game sees it as a right Joy-Con while the mode is on. Hold it
upright, with its top edge up, and swing. Either stick and the d-pad move in the menus.

An Xbox controller and the keyboard have no motion of their own and cannot play it by themselves.

## Motion from another device

A controller without a gyro can take the motion of another program or a phone: DS4Windows,
BetterJoy, SteamGyroDSU and phone apps offer their motion as a "DSU" (or "Cemuhook") server.

1. Start the server and give it the slot of your player: the first slot is player 1.
2. In the game, turn on **Controls > Motion from another device**.
3. If the server is on another device of your network, such as a phone, start the game with its address:
   `--dsu-server 192.168.0.20:26760`. Without it the game asks this PC.

A controller with its own gyro keeps using it. This has been tested with a simulated server only, not yet with a real
one.

## Switch 2 controllers by Bluetooth

The Pro Controller 2 and the Joy-Con 2 play without a cable, with motion and HD rumble. Windows' own Bluetooth page
is not needed: do not add them there.

1. In the game, turn on **Controls > Switch 2 controllers by Bluetooth**.
2. Hold the controller's **Sync** button until its lights run. The game finds it and keeps it.
3. From then on, press any of its buttons while the game is open and it connects.

A left and a right Joy-Con 2 play together as one player. Pairing with this PC makes the controller forget the console
it was paired with: to use it there again, attach it to the console or hold Sync near it.

The option is off by default, because looking for controllers uses the same Bluetooth radio as your other wireless
controllers. **It has not been tried with a real controller yet**: please report how yours behaves, with the
`switch2:` lines of the log (`build/logs`). On Linux it needs BlueZ, which desktop distributions have.

## Stick dead zone

**Controls > Stick dead zone** sets how far a stick must move before the game notices it. *Automatic* uses 10%, and for
Xbox controllers the values Microsoft gives for their sticks (24% left, 26.5% right). If a character walks on its own,
raise it; for a quicker response, lower it. It changes while you play.

## Face buttons

The game shows A, B, X and Y on screen. `--face-buttons` (or `MTF_FACE_BUTTONS`) chooses which button is which:

| Value | What you press |
|---|---|
| `label` (default) | the button printed with that letter: an Xbox pad's A (at the bottom) is the game's A. PlayStation pads, with shapes instead of letters, go by position: circle (right) is A, cross (bottom) is B, triangle X, square Y |
| `position` | the button where the Switch has it: right is A, bottom is B, top is X, left is Y |

Nintendo controllers are the same with either value. The default is `label` because the game names the buttons by
their letters: you press what you read.

The icons the game draws for its buttons are those of the controller or keyboard player 1 is using, following this
choice ([System fonts and button icons](fonts.md#button-icons)).

The rest is where the Switch has it: the triggers are ZL and ZR (a press past half way), the bumpers L and R, start
and select (or the menu and view buttons) + and -, the sticks and the d-pad as they are. The guide, PlayStation or
HOME button and the touchpad belong to your system, not to the game.

## Your own buttons

**Controls > Buttons** (in the game's menu, F1 or + and - together) lists the sixteen buttons of the game. Select one,
then press the button of your gamepad that should do its job. The two trade places: if A goes to ZL, ZL's job goes to
the button A had. No button is ever lost, and *Default* puts one back.

- It works at once, for every gamepad, and stays for the next time. A single Joy-Con keeps its usual buttons.
- The menu itself always answers to the usual buttons, so you can always undo a change.
- The button icons in the game follow your choice the next time it starts, or when you switch
  between the controller and the keyboard.
- The sticks and the directions they give cannot be moved. The keyboard has its own page.

The same on the command line: `--gamepad-map "A=B,B=A"` (or `MTF_GAMEPAD_MAP`), each `button=button` saying which
button of the gamepad presses the game's; `default` for the usual ones. Names: `A B X Y L R ZL ZR PLUS MINUS LS RS LEFT
UP RIGHT DOWN`.

## The keyboard

| Switch | Keys |
|---|---|
| left stick | W A S D |
| right stick | T F G H |
| d-pad | arrow keys |
| A, B, X, Y | L (or ENTER), K (or BACKSPACE), I, J |
| L, ZL | Q, E |
| R, ZR | O, U |
| +, - | ESCAPE, TAB |
| stick clicks | C (left), M (right) |

The left hand holds the stick with the shoulder buttons above it; the right hand has A B X Y in the Switch's diamond
(I on top, J left, K bottom, L right); ENTER and BACKSPACE are A and B for the menus.

To change keys: `--keyboard-map "A=SPACE,B=X"` (each `button=key`, several keys with `/`, `none` for no key). Buttons:
`A B X Y L R ZL ZR PLUS MINUS LS RS LEFT UP RIGHT DOWN LS_UP LS_DOWN LS_LEFT LS_RIGHT RS_UP RS_DOWN RS_LEFT
RS_RIGHT`. Keys: the letters, digits, `SPACE ENTER ESCAPE TAB BACKSPACE LSHIFT RSHIFT LCTRL RCTRL LALT RALT UP DOWN
LEFT RIGHT F1`..`F12`.

## Vibration

Controllers vibrate when the game asks, as on the console. `--vibration 0` turns it off.

**When you hit the ball.** The game vibrates very little during a rally, so this version adds a short vibration of its
own when you hit the ball. It follows the hit: barely there for a soft lob, more for a faster ball, hardest for a full
charge, a smash or a Fever Shot. Each player feels only their own hits.

To turn it off: Settings > Controls > **Vibrate on hits** (just below Vibration), or `--hit-vibration 0`. The game's own
vibration stays. **Vibrate on hits (each player)**, below it, opens the players' page, with the same switch and a
**Strength** from 0 to 200 % for each player. **Full charge touch** adds a light touch when a charge is full. Everything
changes at once. It stays quiet in replays, in online play and when Vibration is off in the game's own options.

**Charge on L2 and R2** (Controls, DualSense only, off by default): when you make a shot with L2 or R2, that trigger gets
harder while you charge and shakes when you hit the ball. Shots with the other buttons leave both triggers still. In the
game, L2 and R2 are ZL and ZR, and they make a shot only if you set the lob or the drop shot to them in the game's own
control options; until then this does nothing. It works by cable and by Bluetooth, for every player's DualSense, and
does not need **HD Haptics+**. While it is on, HD Haptics+ leaves the triggers to it. Not tried yet with several
controllers at once.

**Controller speaker** (Controls, DualSense only) plays the game's hit sounds on the speaker of the controller of
whoever hit the ball, while the TV plays as always. It needs **HD Haptics+** (HD rumble settings), which is off until you
turn it on; **Off** keeps the speaker silent even then. HD Haptics+ also
moves the triggers at every vibration; turn **Charge on L2 and R2** on to keep them still. **Speaker plays** adds the
other players' hits, more quietly (made for several controllers, not tried with them yet); the players' page turns each player's off, and **Controller speaker volume** is in HD
rumble settings. A cable is safer than Bluetooth here: with several controllers by Bluetooth the sound takes much of the
link. By cable, headphones plugged into the controller play these sounds instead of the speaker.

HD rumble (the Switch's fine vibration) plays through RenHDrum for every player, on a Switch Pro Controller, a Switch 2
Pro Controller (USB), a DualSense or an Xbox One S controller. Any number of DualSenses can play it at once. Of the
other three, one of each kind: with two Pro Controllers, for example, the lower-numbered player's has HD rumble and the
other rumbles with its ordinary motors. Other makers' Switch and PlayStation 5 pads use their ordinary motors too.
**HD rumble** off (Controls, `--hd-rumble 0`) uses the ordinary rumble
everywhere; it, **Vibration** and **Rumble strength** change at once.

**HD rumble settings** (Controls, below Rumble strength) is RenHDrum's own page: how it plays the controller in use
(a DualSense's haptics switch and strength, a Pro Controller's Bluetooth mode, an Xbox controller's HD rumble), **Test
vibration** (a tap on the left, then on the right, of player 1's controller), the other controllers' settings and the
advanced ones behind a switch each, and **Reset to recommended**. Changes apply at once and are kept in
`renhdrum.ini`, beside the game, and count for every player's controller.

**HD Haptics+** (DualSense, in HD rumble settings) makes the L2/R2 triggers, while you hold them, react to the
game's vibration, and lets the controller's speaker play the hits. It is off by default. To feel it, turn it on, hold L2 or R2 and choose **Test
vibration**; **Trigger strength** then sets how hard the triggers push. L2 and R2 are the game's ZL and ZR: to give them
other actions, change the buttons in Controls > Buttons.

By cable, a DualSense plays HD rumble as sound, and its volume in Windows would weaken or silence it. The game raises
that volume to 100 % while it uses the controller and puts yours back afterwards. It leaves the volume alone when the
controller is Windows' default audio output: then turn it up yourself if the vibration is weak.

On ordinary motors (an Xbox or PlayStation 4 pad, a generic one, any controller HD rumble is not playing) the game's
fine vibration is turned into the two motors' rumble: its low notes on the heavy motor, its high notes on the light
one, its weak touches lifted so a motor can feel them. A controller stops rumbling within a quarter of a second when
the game stops vibrating. **Rumble strength** (Controls, `--rumble-strength`, 130 % by default, 0 to 300 %) sets how
hard those motors play; it changes at once, and does not touch the controller HD rumble plays.

## Other gamepads

A gamepad the library does not know gets a common layout (buttons 1 top, 2 right, 3 bottom, 4 left, then the
shoulders, select, start). The game's log then shows a line for it, starting with its GUID. If the buttons are wrong:

1. Copy that line into a text file, for example `my-pads.txt`.
2. Fix the button numbers after each name (`a:b2` means button 2 is the bottom face button; `b` right, `x` left,
   `y` top). Tools such as the SDL GameController DB's mapping tools write such lines too.
3. Start the game with `--gamepad-mappings my-pads.txt`.

The same file can correct any controller: its line wins over the library's own.

`--gamepads 0` leaves every gamepad out (the keyboard still works).

## When something is wrong

| What you see | What to do |
|---|---|
| A controller does nothing | Bring the game's window to the front: the game reads controllers only then. It opens in front by itself, but Windows refuses that to a program started from one in the background (its taskbar button flashes instead); `--window-focus 0` also opens it behind. Check the log (`build/logs`) for `input: ... connected` and `desktop: the window is open, ...` |
| The log says `no gamepads (SDL3.dll is not there)` | `SDL3.dll` must be beside the game's program; rebuild or reinstall |
| A button does another's job | Try `--face-buttons position`; for an unknown pad, see [Other gamepads](#other-gamepads) |
| A DualShock 3 is not seen (Windows) | It needs Sony's driver or DsHidMini (see [Notes per family](#notes-per-family)) |
| One of two Pro Controllers, or of two Xbox controllers, rumbles less finely than the other | HD rumble plays on one controller of each of these kinds ([Vibration](#vibration)); DualSenses have no such limit |
| A Switch 2 controller is not seen | Without a cable, turn its option on and hold Sync ([Switch 2 controllers by Bluetooth](#switch-2-controllers-by-bluetooth)); by cable see [Notes per family](#notes-per-family) |
| The game will not start: `player1 and player3 both name the controller ...` | One controller is one player: give one of them another controller, `auto` or `none` ([Choosing who plays](#choosing-who-plays)) |
| The log says `player 2's controller ... is not connected` | Connect it (it becomes player 2 when its place is free), or check the identity with `--list-controllers` |
