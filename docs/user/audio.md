# Sound

The game's sound plays on your PC's default output device (the one Windows or your Linux desktop is set to). Plug in
headphones, unplug them or choose another device while you play, and the sound follows within a few seconds.

## Volume

**Sound > Volume** sets how loud the whole game is on this PC. **Mute in the background** silences the game while another window is active.

## Only the ball and the racket

**Sound > Only ball and racket** plays the hits and the bounces and silences the rest. To choose for yourself, leave it
off and set each volume: music, ball and racket, effects (footsteps, special shots, menus), character voices, umpire and
Talking Flower, crowd. Every change is heard at once, during a match too.

## Speaker layout

`--audio-output` (or `MTF_AUDIO_OUTPUT`):

| Value | What you get |
|---|---|
| `auto` (default) | 5.1 when your device has 6 channels or more, otherwise stereo |
| `stereo` | two channels; the game's 5.1 mix folded down (centre and rear channels mixed into left and right) |
| `5.1` | six channels: front left, front right, centre, subwoofer, rear left, rear right |
| `mono` | one channel |

The game mixes its sound for 5.1, as it does on the console; with a stereo setting it is folded down the way TVs and
receivers commonly do. On Linux the device's channel count is not read, so `auto` gives stereo: choose `5.1` yourself
for a surround setup.

## No sound

`--audio null` runs without sound and keeps the game's timing. If your PC has no output device, the game runs this
way by itself, says why once, and plays the sound as soon as there is a device.

## Recording the sound

`--audio-capture 30` writes the first 30 seconds of the game's sound to a WAV file in `build/captures` (the folder of
`--capture-dir`), named after the run's log.

## Known limits

- Sound has been checked with the project's own tests, not yet by listening to the game: the part of the game this
  version reaches is silent.
