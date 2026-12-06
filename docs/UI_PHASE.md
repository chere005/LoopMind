# LoopMind — UI phase spec (restyle, FBV board, metronome)

Approved on 2026-12-04.
(the artboards "Perform: loop grid", "FBV footswitch modes" and "Metronome").

## 1. Restyle to the mockup

- Dark stage palette. Ground `#0B0C0F`, surfaces `#121419` / `#15171C` / `#171A20`, hairlines `#1E2129` / `#23262F`, text `#E8EAF0`, secondary text `#A3A9B8` / `#8A90A0`.
- State colours: recording `#FF4D5E` (text `#FF6B78`), overdub `#FFB547` (text `#FFC876`), playing `#3DDC97` (text `#5EE6A8`), stopped grey. Each track has an accent colour: `#5B8CFF`, `#A78BFA`, `#34D3C9`, `#F59E6B`, then repeating.
- Fonts: Inter for UI text, JetBrains Mono for numbers. Bundle both as BinaryData; both use the OFL licence.
- Top bar: round play button, a large mono bar.beat.tick counter with beat lights, tempo pill with TAP and time signature, Free/Tempo segmented control, quantize and count-in pills, click pill (opens the metronome panel), guitar input meter, round-trip latency readout, device name, FBV status and the LOOPER | PEDALBOARD switch.
- Grid:
  - Scene buttons in a header row. The active scene is filled green.
  - Track headers have an accent strip, name, FX summary, MON/M/S/FX chips and a volume bar.
  - Cells have rounded corners and a state tint and border. Each shows a state label, layer count, mini waveform in the track colour, length (bars), and a progress ring. While recording, the ring is a live position counter.
  - The footswitch target cell has a white outline plus glow.
- Right inspector: the selected track's FX chain, one card per block. Each card shows a tag, name, detail, arc knobs and a latency readout, with the total at the top. This panel is a placeholder until the FX phase.
- Footer **board strip** (permanent, large type: it is the instructions). A headline "LIVE: Track 2 · Crunch" names the live track and its sound; below it the board is drawn as the player sees it (same component as the overlay), each switch with its label and current meaning: A–D "A · Track 1" over "press to RECORD / CLOSE LOOP / OVERDUB / PLAY" in the state colour, the live track's switch outlined; STOMP–REVERB (and in PEDALBOARD every switch) the effect it switches with ON / OFF; BANK ▲/▼ the A–D page they go to (LOOPER); FUNCTION 2 the mode it switches to; TAP the delay time; holds as a small third line. Presses flash. Board and Tuner buttons sit at the right of the headline.
- **LM logo** (todo): design a LoopMind "LM" logo mark. Use it as the app icon (Windows `.ico` and macOS `.icns` through `juce_add_gui_app` `ICON_BIG`/`ICON_SMALL`), next to the top-bar wordmark, and on an About screen. The mockup's loop-ring glyph is a placeholder.
- Everything stays readable from about 2 m: large cells and high contrast. Repaint at 30–60 Hz from the engine snapshot only; the UI never touches the audio thread.

## 2. FBV board: two modes, LOOPER and PEDALBOARD, no setup

The board is driven by the built-in LoopMind profile (CC20–36 on channel 1, see `tools/fbv/LoopMind-profile.md`). There is no setup wizard. A tap on FUNCTION 2 switches the board between **LOOPER** (building loops) and **PEDALBOARD** (playing over them). The board has two modes because paging through FX banks to reach one effect was too slow on stage. The **live track** is the selected track; its FX are what you hear and record through.

LOOPER:

| Switch | Press | Hold (600 ms) |
|---|---|---|
| A–D (TRACKS) | tracks 1–4 (or the page's four) in the current scene: empty → record, recording → close loop and play, playing → overdub, overdubbing → play; the track becomes live | undo that track's last layer; one layer left → clear |
| A–D (SCENES) | launch scene 1–4 (or the page's four) at the playing scene's loop end; an empty scene becomes selected | – |
| STOMP / MODULATION / DELAY / REVERB | quick effects on the live track: Drive 1 / Drive 2 / Delay / Reverb (reassignable) | – |
| BANK ▲ / ▼ | A–D page up / down by four | BANK ▲: A–D TRACKS ↔ SCENES |
| FUNCTION 1 | add a live empty track (records nothing) | undo the live track's last layer |
| FUNCTION 2 | switch to PEDALBOARD | stop all / play all |
| TAP | delay time | tuner |
| Pedal | input volume (VOL) or the live track's wah (WAH) | – |
| Toe switch | pedal wah ↔ volume | – |
| PEDAL 2 | live track volume | – |

PEDALBOARD (the player's Logic Pro pedalboard on the same board, sticker = the Logic label; every assignment editable):

| Row | Switch | Sticker | Press | Hold (600 ms) |
|---|---|---|---|---|
| back | BANK ▲ | GAIN | pedal target: the pedal (WAH position) sets Drive 1's drive; again: back to the wah | next preset |
| back | FUNCTION 1 | WHAMMY | pedal target: the Whammy on, the pedal sweeps it, the wah off; again: Whammy off, back to the wah | undo the live track's last layer; one layer left → clear |
| back | FUNCTION 2 | LOOPER | switch to LOOPER | record / close / overdub / play the live track's loop |
| middle | BANK ▼ | DLY TIME | pedal target: the pedal sets the delay time, 100–800 ms; again: back to the wah | previous preset |
| middle | STOMP / MODULATION / DELAY / REVERB | TREM / CHORUS / DELAY / REVERB | Tremolo / Chorus / Delay / Reverb | – |
| front | A / B / C / D | AUTO FUNK / PHASER / COMP / DRIVE 2 | Auto-Funk / Phaser / Compressor / Drive 2 | – |
| front | TAP | DRIVE 1 | Drive 1 (on the release) | tuner |
| | pedal, toe switch, PEDAL 2 | | VOL: input volume; WAH: the wah or the aimed target / VOL ↔ WAH / loop volume | – |

FUNCTION 2 is the one deliberate difference from Logic (there: WAH): it stays the mode switch so one tap changes mode the same way in both modes, and the toe switch already plays the wah. With FUNCTION 1 now the WHAMMY, recording in PEDALBOARD is HOLD FUNCTION 2: the hold fires exactly 600 ms after the press, so start and close are equally late and the loop is exactly press to press (stop / play all stays HOLD FUNCTION 2 in LOOPER). Presets stay on HOLD BANK ▲ / ▼; GAIN and DLY TIME act on the release.

- **Screen.** A **LOOPER | PEDALBOARD** segmented switch at the right of the top bar (and the Tab key) switches the mode together with the board. In PEDALBOARD the grid and inspector give way to the pedalboard view, laid out like the board: thirteen footswitches in its three rows (back BANK ▲ / FUNCTION 1 / FUNCTION 2 and the live track and preset where the display is; middle BANK ▼ / STOMP / MODULATION / DELAY / REVERB; front A / B / C / D / TAP), each with its name badge, sticker (GAIN, WHAMMY, LOOPER, DLY TIME, TREM, CHORUS, DELAY, REVERB, AUTO FUNK, PHASER, COMP, DRIVE 2, DRIVE 1), LED, hold and the effect's key knobs; the pedal at the right with VOL / WAH, "→ GAIN" (the target) and its value. Effects on no switch (Wah, Amp, Cab, EQs, Room, plugins) sit in a compact rack strip below, still clickable and with knobs. Click a switch to do what pressing it does; click its name badge to choose what it does (an effect, a plugin insert, a pedal target or nothing); a rack effect's "+" badge puts it on a switch; buttons at the bottom set LOOPER's quick switches. The footer strip uses the same stickers ("AUTO FUNK ON", "PEDAL → GAIN", the pedal "→ GAIN 18.0 dB"). The mode and assignments persist; 1.1.0 settings move to this layout once (switches on the 1.1.0 defaults take the new ones, edited ones stay).

- A press fires on the press edge. A hold fires at 600 ms (the LoopMind preset sets every switch to momentary). A hold on A–D that follows a press which started an overdub first takes that overdub back, so the hold undoes the layer before it.
- A track that becomes live with no FX of its own copies the previous live track's FX, so a second track keeps the same sound. Applying a preset never interrupts other tracks.
- App open: track 1 is live with the factory "Clean" preset (new project), monitoring on.
- An FBV that sends messages no mapping knows shows a status-bar hint ("FBV is not on the LoopMind preset — load LoopMind.fbv in FBV Control"); nothing opens by itself.
- The MIDI learn panel stays available as an optional override: it shows each switch's built-in CC, and any switch can be re-learned or given another action.
- **Board diagram, available at any time.** A full-window overlay draws the physical Shortboard MkII (three rows, pedal column on the right, PEDAL 2 next to the display) with the live headline. Each switch shows its label, current meaning and hold action; pressed switches flash and the pedal shows its position. It opens with the strip's "Board" button or the `B` key; Esc or `B` closes it. It never blocks audio or footswitch actions, and it is the same drawing as the footer strip and the learn panel.
- Tuner: holding TAP mutes the monitor output and shows a full-screen tuner (YIN pitch detection on a worker thread, fed by a lock-free tap of the input). The next TAP press exits it.

## 2a. Views side by side, and the instrument slot

Added on 2026-12-05.

- **Panes.** The main area shows any combination of **LOOPER** (grid + inspector), **KEYS** (the keyboard view) and **PEDALBOARD** (the live chain), **SONG** (the multitrack timeline) and **EDIT** (one song item at full size), toggled by five buttons at the right of the top bar (and F6 / F8 / F7 / F10 / F11; the narrowest windows show shortened labels). One view always stays up. Two groups: the main group (Looper | Song, side by side so loops can be dragged into the song) and the tool group (Pedalboard, Keys, Edit); default arrangement *Columns*: the main group on the left, the tool group stacked in the right column. **Layout** (F5 cycles) also offers *Row* (all side by side, wide screens), *Stack* (all stacked, narrow screens) and any single view at full size. Draggable dividers between every adjacent pair of panes, per-pane weights saved (double-click shares the two sides equally); each pane keeps a usable minimum while there is room (Looper 420 x 240, Song 480 x 240, Edit 480 x 200, Pedalboard and Keys 600 x 240) and scrolls below its layout minimum (Pedalboard 600 x 280, Keys 600 x 400, Edit 600 x 260; the grid and the song scroll by themselves). With more than one view up the footer board strip keeps its readable minimum height (210 px) so the views get the room. The top bar's view toggles keep their place on narrow windows. The track inspector shows beside the grid when the Looper pane is at least 1180 px wide. Visible panes, arrangement and divider positions persist in the app settings (`"panes"`); settings without Song / Edit open with them hidden; settings from before panes open on the saved board mode's view (`PaneLayout`, src/model).
- **Song timeline.** SONG is a multitrack timeline (`SongView`, src/ui): header (Play / Start, position bars.beats and m:ss, Snap Bar / Beat / Off, zoom, Loop to end = keep running past the last item), bar / beat ruler (click or drag locates the playhead), one lane per track (name and colour at the left), playhead drawn across the lanes and followed while playing. Drag a clip cell or a scene header from the Looper into it (a ghost shows where it lands, snapped; a clip lands on the lane under the mouse). Items: click selects (Shift / Cmd adds), drag moves (Option copies), edges trim, top-corner handles set the fades, double-click opens EDIT, right-click menu (split at playhead, duplicate, mute, reverse, edit, delete). Keys while it has focus: Delete, Cmd+D, S (split at playhead), Space (play / stop the song), Home, Cmd+Z / Shift+Cmd+Z (the song's own undo; also while EDIT has focus). Scroll with the wheel or trackpad (Shift: sideways), Cmd + wheel or pinch zooms. A scene header launches on release so it can also be dragged out. Pure helpers (snap, drop placement, peaks) are in `src/model/SongLayout.h`.
- **Board mode vs panes.** The board mode (Tab, FUNCTION 2, the footer's mode badge) decides what the footswitches do; the panes are independent. A bar under the LOOPER or PEDALBOARD toggle marks the board mode. With exactly one of Looper / Pedalboard visible, that single board view follows the mode (the pre-pane behaviour); with both or neither, the mode changes only the board. Hiding the active mode's view changes nothing on the board.
- **Instrument slot.** An instrument is chosen like an effect, not as the input: the first row of a track's FX panel in the Mixer is **Instrument**: a menu (None, then Pianos, Organs, Synths, Moog-style, Pads / Drums, Plugins), On / Off (off: silent, voices kept), prev / next preset, the five macro knobs, Edit (plugin editor, or the built-in instrument's panel). A sound makes the track an instrument track (fresh instrument tracks get the chain's EQ on, amp / cab off); None returns it to its audio input, which is kept. The track header's input selector lists audio inputs only and shows a read-only "Instrument: <name>" while the slot is used. Projects store `"instrument": { "slot": 1, "on": ..., "preset", "macros", "midiIn", "plugin" }`; an `"instrument"` without `"slot"` (1.1.0, chosen in the input selector) migrates into the slot, switched on, with a valid audio input for None.
- **Keys picker.** The Keys view has the instrument picker for the keys' track (`InstrumentTracks::keysTrack`: the selected track if it plays an instrument, else the keyboard's focus track, else the selected track): category tabs, one button per sound, None, prev / next, On / Off, knobs, **New instrument track**. Pads / mapping tools sit in one row under the heading so the view fits a half-height pane.
- **Learn targets.** Actions **Next / Previous instrument preset (keys' track)** (`nextInstrument`, `prevInstrument`, appended) can be put on any keyboard control (Keys view > Action) or learned on the board. The engine hands them to the message thread (a new instrument allocates), which steps the built-in presets in picker order. Layout defaults are unchanged.

## 3. Metronome

Already in v0: on/off, level, one output pair, and time-signature numerator 1–32. Extend it to:

- **Outputs:** up to 4 destinations, each a mono channel or stereo pair of the device outputs, each with its own level and on/off. Example: Out 3/4 (headphones) at −6 dB plus Out 7/8 (in-ear) at −12 dB, while Out 1/2 (PA) gets no click. The defaults depend on the device:
  - Scarlett 18i20: Out 7/8 (Headphones 1).
  - Scarlett 8i8: Out 3/4 (Headphones 1).
  - Any other device: Out 1/2.
  Show the device's channel names (JUCE `getOutputChannelNames()`).
- **Volume:** a master click level in dB from −60 to +6, plus an accent level relative to normal clicks. Both are smoothed with no zipper noise. Continuous MIDI mapping is already possible.
- **Beats per measure:** a stepper from 1 to 32, plus a beat unit of 2, 4, 8 or 16, shown as a big "7/8" in the panel and the transport. Each beat has an accent pattern; tap a beat dot to cycle it accent → normal → silent. The default is beat 1 accented.
- **Subdivision:** none, 8ths, triplets or 16ths, at their own lower level.
- **Sound:** Classic (sine blip), Wood, Hi-hat. All are synthesised at prepare time into preallocated buffers.
- **When:** always; only while recording and during count-in; or off during plain playback. Count-in always clicks.
- **Time signature changes with loops present:** the loop audio never changes. In Tempo mode, ask before changing it, because it re-grids bars. In Free mode the master length stays, and bars are re-derived. If the new bar does not divide the master length evenly, the panel warns.
- **Tests:** click sample positions for 7/8 and 5/4 with subdivisions; routing to two destinations with different levels; nothing on the excluded outputs; silent beats produce no click; level changes are smoothed; zero allocations.
