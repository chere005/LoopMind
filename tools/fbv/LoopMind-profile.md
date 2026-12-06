# LoopMind preset for the Line 6 FBV Shortboard MkII

LoopMind has this map built in (`src/midi/FbvLoopMindProfile.h`). Load the preset
into the board once with Line 6 **FBV Control** and the board works in LoopMind with
no setup. The preset file itself is `LoopMind.fbv` (made separately from these
settings).

## Settings for every row

| Field | Value |
|---|---|
| MIDI Command | MIDI CC |
| Port | 1 |
| Channel | 1 |
| Switch Mode (switches) | Momentary (sends Max on press, Min on release) |
| Min | 0 |
| Max | 127 |

The pedals send their position as the CC value, Min 0 (heel) to Max 127 (toe).

## Rows

| Control (FBV Control) | MIDI Command | Value (CC #) | Port | Channel | Switch Mode | Min | Max | LoopMind |
|---|---|---|---|---|---|---|---|---|
| FUNCTION1 | MIDI CC | 20 | 1 | 1 | Momentary | 0 | 127 | Undo last layer on the live track; hold = redo |
| FUNCTION2 | MIDI CC | 21 | 1 | 1 | Momentary | 0 | 127 | Stop all / play all; hold = show the board |
| BANK UP | MIDI CC | 22 | 1 | 1 | Momentary | 0 | 127 | Next FX preset bank |
| BANK DOWN | MIDI CC | 23 | 1 | 1 | Momentary | 0 | 127 | Previous FX preset bank |
| STOMP | MIDI CC | 24 | 1 | 1 | Momentary | 0 | 127 | FX preset 1 of the bank on the live track |
| MODULATION | MIDI CC | 25 | 1 | 1 | Momentary | 0 | 127 | FX preset 2 |
| DELAY | MIDI CC | 26 | 1 | 1 | Momentary | 0 | 127 | FX preset 3 |
| REVERB | MIDI CC | 27 | 1 | 1 | Momentary | 0 | 127 | FX preset 4 |
| A | MIDI CC | 28 | 1 | 1 | Momentary | 0 | 127 | Track 1: record / close loop / overdub / play; hold = undo (or clear) |
| B | MIDI CC | 29 | 1 | 1 | Momentary | 0 | 127 | Track 2 (same as A) |
| C | MIDI CC | 30 | 1 | 1 | Momentary | 0 | 127 | Track 3 (same as A) |
| D | MIDI CC | 31 | 1 | 1 | Momentary | 0 | 127 | Track 4 (same as A) |
| TAP | MIDI CC | 32 | 1 | 1 | Momentary | 0 | 127 | Tap tempo; hold = tuner |
| TOE SWITCH | MIDI CC | 33 | 1 | 1 | Momentary | 0 | 127 | Pedal between wah and volume |
| PEDAL (wah position) | MIDI CC | 34 | 1 | 1 | – | 0 | 127 | Wah on the live track (volume if its sound has no wah) |
| PEDAL (volume position) | MIDI CC | 35 | 1 | 1 | – | 0 | 127 | Live track volume |
| PEDAL 2 (ext. expression jack) | MIDI CC | 36 | 1 | 1 | – | 0 | 127 | Live track volume |

## Notes

- Every switch must be **Momentary**: LoopMind's 600 ms holds (undo, redo, board,
  tuner) need the release message.
- All rows on **Port 1**. The board also shows up as further MIDI ports on Windows;
  LoopMind drops copies of a message that arrive on more than one of them.
- If the board sends anything LoopMind does not know (for example the FBV-Default
  preset's MMC commands), LoopMind's status bar says "FBV is not on the LoopMind
  preset — load LoopMind.fbv in FBV Control".
- Any switch can still be re-learned in LoopMind's **MIDI / FBV** window; a learned
  binding replaces that switch's CC from this table.
