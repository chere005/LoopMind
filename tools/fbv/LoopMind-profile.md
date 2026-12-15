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
| FUNCTION1 | MIDI CC | 20 | 1 | 1 | Momentary | 0 | 127 | Add a track in LOOPER, aim Whammy in PEDALBOARD. Hold to undo. |
| FUNCTION2 | MIDI CC | 21 | 1 | 1 | Momentary | 0 | 127 | Tap to change modes. Hold to stop or play all in LOOPER, or cycle the live track in PEDALBOARD. |
| BANK UP | MIDI CC | 22 | 1 | 1 | Momentary | 0 | 127 | Next track page in LOOPER, hold to switch scenes at loop end / immediately. In PEDALBOARD tap for Gain or hold for the next preset. |
| BANK DOWN | MIDI CC | 23 | 1 | 1 | Momentary | 0 | 127 | Previous track page in LOOPER, hold to redo the last undone layer. In PEDALBOARD tap for Delay Time or hold for the previous preset. |
| STOMP | MIDI CC | 24 | 1 | 1 | Momentary | 0 | 127 | Scene 1 in LOOPER, Tremolo in PEDALBOARD |
| MODULATION | MIDI CC | 25 | 1 | 1 | Momentary | 0 | 127 | Scene 2 in LOOPER, Chorus in PEDALBOARD |
| DELAY | MIDI CC | 26 | 1 | 1 | Momentary | 0 | 127 | Scene 3 in LOOPER, Delay in PEDALBOARD |
| REVERB | MIDI CC | 27 | 1 | 1 | Momentary | 0 | 127 | Scene 4 in LOOPER, Reverb in PEDALBOARD |
| A | MIDI CC | 28 | 1 | 1 | Momentary | 0 | 127 | First track on the page in LOOPER. In PEDALBOARD tap for Auto-Funk or hold for preset 1. |
| B | MIDI CC | 29 | 1 | 1 | Momentary | 0 | 127 | Second track in LOOPER. In PEDALBOARD tap for Phaser or hold for preset 2. |
| C | MIDI CC | 30 | 1 | 1 | Momentary | 0 | 127 | Third track in LOOPER. In PEDALBOARD tap for Compressor or hold for preset 3. |
| D | MIDI CC | 31 | 1 | 1 | Momentary | 0 | 127 | Fourth track in LOOPER. In PEDALBOARD tap for Drive 2 or hold for preset 4. |
| TAP | MIDI CC | 32 | 1 | 1 | Momentary | 0 | 127 | Switch scene timing in LOOPER, Drive 1 in PEDALBOARD. Hold for the tuner. |
| TOE SWITCH | MIDI CC | 33 | 1 | 1 | Momentary | 0 | 127 | Pedal between wah and volume |
| PEDAL (wah position) | MIDI CC | 34 | 1 | 1 | – | 0 | 127 | Wah on the live track (volume if its sound has no wah) |
| PEDAL (volume position) | MIDI CC | 35 | 1 | 1 | – | 0 | 127 | Live track volume |
| PEDAL 2 (ext. expression jack) | MIDI CC | 36 | 1 | 1 | – | 0 | 127 | Live track volume |

## Notes

- Set every switch to **Momentary** so LoopMind receives the release message.
- In PEDALBOARD, hold A–D for 600 ms to recall a sound from the current preset page.
  The first page has Clean, Crunch, Lead and Ambient. A short tap toggles the effect on release.
- All rows on **Port 1**. The board also shows up as further MIDI ports on Windows;
  LoopMind drops copies of a message that arrive on more than one of them.
- If the board sends anything LoopMind does not know (for example the FBV-Default
  preset's MMC commands), LoopMind's status bar says "FBV is not on the LoopMind
  preset — load LoopMind.fbv in FBV Control".
- Any switch can still be re-learned in LoopMind's **MIDI / FBV** window; a learned
  binding replaces that switch's CC from this table.
