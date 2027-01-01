# ModResEQ

A ten-band resonant equalizer effect for the Akai MPC, after the Serge VC Resonant Equalizer (VCResEQ), with the Serge
modules that suit moving it. Original code, built with the MPC Plugin SDK (MIT); nothing is copied from Serge or Random Source, whose names are used
only to say what inspired it.

![The EQ page](screenshots/eq.png)

## The equalizer

The bands sit at the module's frequencies: 29, 61, 115, 218, 411, 777, 1.5k, 2.8k, 5.2k and 11k Hz. Each knob works like
the module's: flat in the middle, 12 dB of boost at 3 o'clock and of cut at 9. Past 3 o'clock the band rings
("Reso 1" to "Reso 100"); below 9 it rejects more ("Cut 1" to "Cut 100"). With everything flat the sound is unchanged.

Each band is a two-pole band-pass, 6 dB per octave either side, about an octave wide up to 3 o'clock. 29 Hz and 11 kHz are
wider. Past 3 o'clock the band narrows sharply; fully up it is close to oscillating (777 Hz rings for about 0.4 s, 115 Hz
for about 3 s). **The bands overlap, so the knobs affect each other:** with 411 Hz at 3 o'clock, 218 and 777 Hz come up by
about 6 dB. The figures on a knob are true at its frequency while its neighbours are flat.

- **Feedback** sends MAIN back to the input. It starts to howl at about 90 % (93 % with the bands flat, 84 % with one
  fully resonant), at the strongest band, and keeps going with no input until you turn it down.
- **All Bands** moves every band together.
- **Output:** Main, the Even bands (61, 218, 777, 2.8k, 11k), the Odd bands (29, 115, 411, 1.5k, 5.2k), or Stereo, with
  Odd on the left and Even on the right (made from the left and right inputs mixed). Counted from the lowest band: 29 Hz is
  the first. The module's manual calls Even the Upper comb and Odd the Lower comb.

## Installing

Needs MPC OS 3.10.1 or later, with Preferences > Enhancements (Beta) > Enable Enhancements and External Plugin Support on.
Copy the folder `deltaphoenix78 - VST - ModResEQ` from the zip into a folder named `VST2 Plugins` on any drive, restart the
MPC, and add ModResEQ as an insert effect. It is also built for the MPC Sample (firmware 1.4.0 or later, as Knob FX), where
it has not been tested.

## Pages

| Key | Pages (press again for the next) | |
|---|---|---|
| F1 | EQ | The bars show where each band is now, with its modulation. Q-Links: the ten bands, Feedback and Mix, then the bottom row. |
| F2 | BAND INS, MORE INS | Each band's own input and amount, as on the module, and inputs for Feedback and All Bands. |
| F3 | SLOPES, SMOOTH | Two Universal Slopes; Smooth and Stepped. |
| F4 | SHIFT, ENVELOPE | Shift register with Ripple, and the Random Source; the Envelope Detector. |
| F5 | MATRIX (six times) | 8 sources by 12 destinations on one screen. Each press gives the Q-Links the next sixth, tinted yellow. |
| F6 | SETUP | Tempo Rate, Limiter, and Lights (off: the bars stop following modulation). |

An amount of 100 % moves a band from one end of its knob to the other, so turn a band down to leave room for a positive
amount to raise it.

## Presets

Eight built-in programs. A preset you save on the MPC shows its own name; the MPC does not tell a plugin that name, so
ModResEQ looks for the preset file with the same settings on the MPC's drives. The name can take a moment to appear. If no
file matches, for example in a project whose sound was changed after the preset was loaded, it shows "Own Sound".

## Modules

MPC effects receive no MIDI, so modules start from **Hit** (an attack in the audio) or **Tempo** (a pulse every Tempo Rate).

- **Envelope Detector:** the loudness of the audio, and Hit and Gate. Listen To makes it hear only the lows or highs.
- **Universal Slope A and B (DUSG):** Env (one rise and fall per pulse), LFO, Clock (a pulse per slope) or Glide.
- **Smooth and Stepped (SSG):** Smooth glides after its input or runs as an LFO. Stepped samples its input at each clock,
  or climbs up and down stairs. Coupler is high while Stepped is above Smooth.
- **Random Source:** smooth, stepped or on/off, at its own rate or clocked.
- **Analog Shift Register:** takes a value on each clock and passes it from band to band. **Ripple** sets how far the bands
  move, Ripple Way the direction: Up, Down, Out from the middle, or In to it.

## Not from the module

Modulating Feedback, the Limiter, Mix, All Bands, Stereo and Ripple are additions. The module's second input and its
ten separate band outputs are left out: an MPC effect has one stereo input and output. Frequencies come from the
module's manual, and the filter shapes from a description of its circuit; the hardware itself (exact Q, distortion) was not
measured.

## Status

1.0.1, for MPC OS 3.10.1 or later. Tested on an MPC Live 3 (MPC OS 3.11.0). One copy took about 3 % of the MPC's CPU meter in the heaviest setup tried.
Measured on a computer (`tests/modreseq_test.cpp`): every band peaks at its frequency,
+12 and -12 dB at 3 and 9 o'clock, +26 dB fully up, flat equals the input. CPU is about 0.3 % of a desktop core.
On the MPC Sample (Knob FX): Ripple, Feedback, Mix; with SHIFT All Bands, Tempo Rate, Output.
The skin is drawn by `design/make_skin.py`.

## Building

Needs the MPC Plugin SDK 1.2. Put this folder in the SDK as `plugins/ModResEQ`, then run from the SDK's folder:

    python3 tools/build.py plugins/ModResEQ

If you change a parameter or the look, run `python3 plugins/ModResEQ/design/make_skin.py` and build again. The first lines of
each file in `tests/` say how to run it.

## License

Copyright (C) 2026-2027 deltaphoenix78. ModResEQ is free software under the GNU General Public License, version 3 only,
without any warranty; see `LICENSE`. If you share a changed version, share its source under the same
license. The MPC Plugin SDK, which is built into the plugin, is under the MIT license; see `LICENSE-SDK.txt`.

## Changes

- **1.0.1:** pushing the big encoder (or a double tap) on a choice, such as a band's In, no longer opens an empty screen that
  only the MENU button leaves. Turn the encoder or the Q-Link to change the choice.
- **1.0.0:** a saved preset shows its own name; all knobs on the screen follow when a preset is loaded; the Upper and Lower
  bands are now called Even and Odd. The sound and saved projects are unchanged.
- **0.3.0:** Feedback howls at about 90 % instead of about 50 %, and its level at 100 % is lower. Projects saved earlier keep
  their Feedback setting but get less of it: turn it up to have it howl again. The Howl program is reset to match.
- **0.2.0:** filters matched to notes on the module's circuit. Boosts stay broad up to 3 o'clock; resonance is much sharper and
  longer; 29 Hz and 11 kHz are wider; cuts no longer correct for their neighbours, so knobs interact. Projects saved with
  0.1.0 load with the same knob positions and sound different.
- **0.1.0:** first version.
