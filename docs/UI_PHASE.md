# LoopMind — UI phase spec (restyle, FBV board, metronome)

Approved on 2026-12-04.
(the artboards "Perform: loop grid", "FBV footswitch modes" and "Metronome").

## 1. Restyle to the mockup

- Dark stage palette. Ground `#0B0C0F`, surfaces `#121419` / `#15171C` / `#171A20`, hairlines `#1E2129` / `#23262F`, text `#E8EAF0`, secondary text `#A3A9B8` / `#8A90A0`.
- State colours: recording `#FF4D5E` (text `#FF6B78`), overdub `#FFB547` (text `#FFC876`), playing `#3DDC97` (text `#5EE6A8`), stopped grey. Each track has an accent colour: `#5B8CFF`, `#A78BFA`, `#34D3C9`, `#F59E6B`, then repeating.
- Fonts: Inter for UI text, JetBrains Mono for numbers. Bundle both as BinaryData; both use the OFL licence.
- The top bar groups the project menu, click, transport, position, tempo and time signature with the transport target, FBV mode, input meter and output level. Loops mode adds Free / Tempo and the count-in. Device status appears when space allows. The second row separates **Layout** from **Panes**.
- Grid:
  - Scene buttons in a header row. The active scene is filled green.
  - Track headers show the name, colour, current source, a fixed-size keyboard or waveform button, level and pan. The compact row reads **MON · S · M · R · FX** in Multitrack and **MON · S · M · FX** in Loops.
  - Cells have rounded corners and a state tint and border. Each shows a state label, layer count, mini waveform in the track colour, length (bars), and a progress ring. While recording, the ring is a live position counter.
  - The footswitch target cell has a white outline plus glow.
- Right inspector: the selected track's FX chain, one card per block. Each card shows a tag, name, detail, arc knobs and a latency readout, with the total at the top. This panel is a placeholder until the FX phase.
- The **board strip** names the Input FX input and sound. The diagram shows each switch's current action and hold. Presses flash and the pedal shows its position. Under **LoopMind ▸ Board**, choose **Auto**, **Always show it** or **Hidden**. Auto hides the strip in Arrange, when Pedalboard is visible, or when Loops and Multitrack share the screen with another pane.
- **LM logo** (todo): design a LoopMind "LM" logo mark. Use it as the app icon (Windows `.ico` and macOS `.icns` through `juce_add_gui_app` `ICON_BIG`/`ICON_SMALL`), next to the top-bar wordmark, and on an About screen. The mockup's loop-ring glyph is a placeholder.
- Everything stays readable from about 2 m: large cells and high contrast. Repaint at 30–60 Hz from the engine snapshot only; the UI never touches the audio thread.

## 2. FBV board: two modes, LOOPER and PEDALBOARD, no setup

The board is driven by the built-in LoopMind profile (CC20–36 on channel 1, see `tools/fbv/LoopMind-profile.md`). There is no setup wizard. A tap on FUNCTION 2 switches the board between **LOOPER** (building loops) and **PEDALBOARD** (playing over them). The board has two modes because paging through FX banks to reach one effect was too slow on stage. The **live track** is the selected track; its FX are what you hear and record through.

LOOPER with the Loops transport target (for the Multitrack target see [Multitrack recording](SONG-TRACKS.md))

| Switch | Press | Hold (600 ms) |
|---|---|---|
| A–D | Record, close or mute the track on the current page. In Overdub mode a press on a playing loop starts an overdub. | Undo the last layer, or clear the only layer |
| STOMP / MODULATION / DELAY / REVERB | Launch scenes 1–4 at loop end or immediately, on the release. Selecting an empty scene keeps the current one playing until you arm a track. | presets 1–4 of the current page |
| BANK ▲ / ▼ | Page A–D by four tracks | BANK ▲ switches scenes at loop end / immediately; BANK ▼ redoes the last undone layer |
| FUNCTION 1 | add a live empty track (records nothing) | undo the live track's last layer |
| FUNCTION 2 | switch to PEDALBOARD | switch scene timing between loop end and immediate |
| TAP | stop all / play all (on the release) | tuner |
| Pedal | input volume (VOL) or the Input FX wah (WAH) | – |
| Toe switch | pedal wah ↔ volume | – |
| PEDAL 2 | live track volume | – |

PEDALBOARD (the player's Logic Pro pedalboard on the same board, sticker = the Logic label; every assignment editable):

| Row | Switch | Sticker | Press | Hold (600 ms) |
|---|---|---|---|---|
| back | BANK ▲ | GAIN | pedal target: the pedal (WAH position) sets Drive 1's drive; again: back to the wah | next preset |
| back | FUNCTION 1 | WHAMMY | pedal target: the Whammy on, the pedal sweeps it, the wah off; again: Whammy off, back to the wah | undo the live track's last layer; one layer left → clear |
| back | FUNCTION 2 | LOOPER | switch to LOOPER | record / close / overdub / play the live track's loop |
| middle | BANK ▼ | DLY TIME | pedal target: the pedal sets the delay time, 100–800 ms; again: back to the wah | previous preset |
| middle | STOMP / MODULATION / DELAY / REVERB | TREM / CHORUS / DELAY / REVERB | Tremolo / Chorus / Delay / Reverb on release | presets 1–4 of the current page |
| front | A / B / C / D | AUTO FUNK / PHASER / COMP / DRIVE 2 | Auto-Funk / Phaser / Compressor / Drive 2 on the press | – |
| front | TAP | DRIVE 1 | Drive 1 (on the release) | tuner |
| | pedal, toe switch, PEDAL 2 | | VOL: input volume; WAH: the wah or the aimed target / VOL ↔ WAH / loop volume | – |

FUNCTION 2 is the one deliberate difference from Logic (there: WAH): it stays the mode switch so one tap changes mode the same way in both modes, and the toe switch already plays the wah. With FUNCTION 1 now the WHAMMY, recording in PEDALBOARD is HOLD FUNCTION 2: the hold fires exactly 600 ms after the press, so start and close are equally late and the loop is exactly press to press (stop / play all is TAP in LOOPER; HOLD FUNCTION 2 there switches the scene timing). Hold STOMP, MODULATION, DELAY or REVERB to recall presets directly (in both modes) or hold BANK ▲ / ▼ to step through them. Short taps on these switches act on release; A–D act on the press.

Each preset hold names its preset ("hold: Clean"; an empty slot on the page reads "hold: preset 3"), in both modes, in the Pedalboard view, the footer strip and the full board. The switch whose hold recalls the live track's preset reads "hold: ▶ Clean" on a gold mark (the presets strip's gold, on the hold line, so it is never mistaken for an effect's LED or a scene's PLAYING). The display tile shows the preset's name in gold and the switch that holds it ("▶ hold REVERB"), or "on page 2" when the switches recall another page; then no switch is marked. PEDALBOARD keeps the rack in the bottom strip (the tiles already name the page's four presets; the LOOPER view lists them all).

- **Screen.** Click **FBV Looper** or **FBV Pedals** in the top bar, press **Tab** or tap **FUNCTION 2** to switch board modes. Open the Pedalboard pane with **F7**. It mirrors the thirteen footswitches in three rows (back BANK ▲ / FUNCTION 1 / FUNCTION 2 and the live track and preset where the display is; middle BANK ▼ / STOMP / MODULATION / DELAY / REVERB; front A / B / C / D / TAP), each with its name badge, sticker (GAIN, WHAMMY, LOOPER, DLY TIME, TREM, CHORUS, DELAY, REVERB, AUTO FUNK, PHASER, COMP, DRIVE 2, DRIVE 1), LED, hold and the effect's key knobs; the pedal at the right with VOL / WAH, "→ GAIN" (the target) and its value. Effects on no switch (Wah, Amp, Cab, EQs, Room, plugins) sit in a compact rack strip below, still clickable and with knobs. Click a switch to do what pressing it does; click its name badge to choose what it does (an effect, a plugin insert, a pedal target or nothing); a rack effect's "+" badge puts it on a switch; buttons at the bottom set LOOPER's quick switches. The footer strip uses the same stickers ("AUTO FUNK ON", "PEDAL → GAIN", the pedal "→ GAIN 18.0 dB"). The mode and assignments persist; 1.1.0 settings move to this layout once (switches on the 1.1.0 defaults take the new ones, edited ones stay).

- A press fires on the press edge. A hold fires at 600 ms (the LoopMind preset sets every switch to momentary); after a press that started a recording, the undo hold fires at 1.5 s by default (Settings: Record hold to undo, 0.6–3 s). A hold on A–D that follows a press which started an overdub first takes that overdub back, so the hold undoes the layer before it.
- The looper has one sound, the Input FX: every track on its input records it, and a recorded loop keeps the sound it was recorded with. Applying a preset never changes a loop.
- App open: track 1 is live with the factory "Clean" preset (new project), monitoring on.
- An FBV that sends messages no mapping knows shows a status-bar hint ("FBV is not on the LoopMind preset — load LoopMind.fbv in FBV Control"); nothing opens by itself.
- The MIDI learn panel stays available as an optional override: it shows each switch's built-in CC, and any switch can be re-learned or given another action.
- **Board diagram, available at any time.** A full-window overlay draws the physical Shortboard MkII (three rows, pedal column on the right, PEDAL 2 next to the display) with the live headline. Each switch shows its label, current meaning and hold action; pressed switches flash and the pedal shows its position. It opens with **LoopMind ▸ Board ▸ Show the board full screen** or the `B` key; Esc or `B` closes it. It never blocks audio or footswitch actions, and it is the same drawing as the footer strip and the learn panel.
- Tuner: holding TAP mutes the monitor output and shows a full-screen tuner (YIN pitch detection on a worker thread, fed by a lock-free tap of the input). The next TAP press exits it.

## 2a. Layouts, panes and track sources

### Layout

| Preset | Initial split | Common action |
|---|---|---|
| **Tiles** | Loops 48.5% and Multitrack above Pedalboard and Keys. The two go in a column on the right only where Loops still shows eight scenes and Multitrack as much | Record, arrange and play instruments together |
| **Perform** | Full-width Loops with the board strip in Auto | Trigger loops using the visible footswitch guide |
| **Arrange** | Loops 46% left, Multitrack 54% right | Copy loops to the timeline |
| **Studio** | Loops 48% left, Pedalboard above Keys in equal shares on the right | Adjust sounds and see the grid together |
| **Focus** | One view fills the area under the transport and layout controls | Switch views without changing the saved split |

Use the **Layout** dropdown to choose a preset. Tiles is the first-launch layout.
Existing settings restore the saved panes and divider positions. Tiles, Arrange and Studio
remember their own splits. The divider above tools placed below the main panes has its own
position, 70% at first. **Reset split** restores the current layout's defaults.

### Panes

- Toggle **Loops** (F6), **Multitrack** (F10), **Pedalboard** (F7), **Keys** (F8)
  and **Track** (F11) directly. One pane always remains visible. Outside Focus,
  F5 and the arrangement menu offer columns, side by side and stacked.
- In **Focus**, **Loops** shows the grid and **Multitrack** shows the timeline.
  The pane buttons and shortcuts switch views. The board strip stays hidden. Use **Restore layout** to
  return to the prior panes, dividers and board strip, even after a restart.
  Clicking **Focus** in a pane header opens that view directly.
  The Loops inspector appears at 1180 px of pane width. Loops and Multitrack scroll
  their own content. Dividers and the window stop where Pedalboard (480 × 220), Track (480 × 190) and
  Keys (944 × 349, its panels beside a readable keyboard) still fit; showing one in a smaller window
  makes the window larger, as far as the screen allows. Keys never scrolls.
- Changing layouts keeps the transport target and the board mode. **Show Multitrack** or
  **Show Loops** reveals a hidden target. All named layouts stay in place
  when the board mode changes. In custom arrangements with Loops visible and
  Pedalboard hidden, switching to FBV Pedals replaces Loops with Pedalboard.
- Clicking in Loops or Multitrack targets it unless a pending or active recording prevents
  the change. When both panes are visible a green edge marks Loops and a red edge
  marks Multitrack. F12 explicitly switches the target and reveals it.

### Multitrack timeline

- The add buttons under the last lane add an audio or an instrument lane. The click needs none: its row
  is always there under the ruler, with a metronome switch at the right end. While the click is on, the
  row also has its level and **M**, and a tick on every beat.
- With Loops and Multitrack together, **Add to Multitrack** copies a recorded loop onto the
  selected timeline track at the playhead, following Snap. Dragging a cell or scene
  header shows a preview of where it will land. The Multitrack header has Snap, Stop at
  end, Loop, Stems and zoom; from 860 px these share the row of the pane's name, and a narrow pane drops the Snap caption. Click or drag the ruler to move the playhead.
- Select one Multitrack item and click **Edit clip** when both panes are visible, or
  double-click the item to open the **Track** pane. Drag items to move them, Option-drag
  to copy, drag the edges to trim and use the top corners for fades. Right-click for
  split, duplicate, mute, reverse, edit or delete. Shift or Cmd extends the selection.
- In Multitrack mode click **R** on each lane to arm it (one lane per input; a lane you add comes armed), then press the **R key** to
  start or stop recording. Without arms the selected lane records. Each active
  lane shows **REC** with its own growing waveform. **MON** lets you hear the selected
  and armed tracks, with one monitor per hardware input and channel configuration.
  Undo in Multitrack or Track removes all takes and captured loops from that pass.
  See [Multitrack recording](SONG-TRACKS.md) for the board controls.
- With Multitrack focused, Delete removes items, Cmd+D duplicates them and S splits
  at the playhead. Space plays or stops. Home, like the button left of Play,
  stops and goes to the beginning of the selection or loop region, then of the song. Cmd+Z and Shift+Cmd+Z
  undo and redo Multitrack edits.
  Scroll with the wheel or trackpad, Shift to scroll sideways, and Cmd+wheel or
  pinch to zoom. Snap, drop placement and peaks live in `src/model/SongLayout.h`.

### Track sources

- In either Loops or Multitrack, click the current source to choose an input or sound.
  Click the **keyboard icon** to switch to the last chosen built-in instrument, or
  the **waveform icon** to return to the previous audio input. Both keep existing
  clips. Source changes lock during recording. Multitrack records the built-in instrument's stereo audio and saves
  its preset ID with the track. Arming is temporary.
- Loops tracks also support plugin instruments. The Mixer instrument slot has
  None, built-in sounds and plugins, On / Off, previous and next sounds, five
  knobs and Edit. Older projects with an instrument as the input open with that
  sound in the slot and an audio input available for None.
- When Multitrack instruments receive keyboard notes, **Keys** shows the destination
  tracks and sounds above the keyboard, without the panels. Use the Multitrack headers to change sounds.
  Otherwise the picker edits the selected Loops instrument or the keyboard's
  focus track. The view has one layout: the sounds on the left (every group at once, without a menu;
  on a screen lower than the minimum a button per group over the chosen one's sounds), the keyboard in the middle, the slot and its knobs on the right (`KeysOverlay::kMinimumWidth`, `kMinimumHeight`). The drawing's control
  groups are in the Oxygen's order: faders with their buttons, knobs over the transport, pads.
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
