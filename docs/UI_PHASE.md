# LoopMind — UI phase spec (restyle, footswitch modes, metronome)

Approved by Sean on 2026-12-04. The mockup is the reference: https://claude.ai/artifact/12jHM7rYAo1UfzZa1Eq1m3
(the artboards "Perform: loop grid", "FBV footswitch modes" and "Metronome").

## 1. Restyle to the mockup

- Dark stage palette. Ground `#0B0C0F`, surfaces `#121419` / `#15171C` / `#171A20`, hairlines `#1E2129` / `#23262F`, text `#E8EAF0`, secondary text `#A3A9B8` / `#8A90A0`.
- State colours: recording `#FF4D5E` (text `#FF6B78`), overdub `#FFB547` (text `#FFC876`), playing `#3DDC97` (text `#5EE6A8`), stopped grey. Each track has an accent colour: `#5B8CFF`, `#A78BFA`, `#34D3C9`, `#F59E6B`, then repeating.
- Fonts: Inter for UI text, JetBrains Mono for numbers. Bundle both as BinaryData; both use the OFL licence.
- Top bar: round play button, a large mono bar.beat.tick counter with beat lights, tempo pill with TAP and time signature, Free/Tempo segmented control, quantize and count-in pills, click pill (opens the metronome panel), guitar input meter, round-trip latency readout, device name and FBV status.
- Grid:
  - Scene buttons in a header row. The active scene is filled green.
  - Track headers have an accent strip, name, FX summary, MON/M/S/FX chips and a volume bar.
  - Cells have rounded corners and a state tint and border. Each shows a state label, layer count, mini waveform in the track colour, length (bars), and a progress ring. While recording, the ring is a live position counter.
  - The footswitch target cell has a white outline plus glow.
- Right inspector: the selected track's FX chain, one card per block. Each card shows a tag, name, detail, arc knobs and a latency readout, with the total at the top. This panel is a placeholder until the FX phase.
- Footer footswitch strip: A–D show the next action for each track in the current scene, followed by the fixed switch labels. It follows the current board mode.
- **LM logo** (todo): design a LoopMind "LM" logo mark. Use it as the app icon (Windows `.ico` and macOS `.icns` through `juce_add_gui_app` `ICON_BIG`/`ICON_SMALL`), next to the top-bar wordmark, and on an About screen. The mockup's loop-ring glyph is a placeholder.
- Everything stays readable from about 2 m: large cells and high contrast. Repaint at 30–60 Hz from the engine snapshot only; the UI never touches the audio thread.

## 2. FBV footswitch modes (LOOP / FX)

FUNCTION 2 toggles the board mode. The mode is shown large on screen in green for LOOP and amber for FX. Switching modes never interrupts audio.

| Switch | LOOP | FX |
|---|---|---|
| A–D | rec/play/overdub on tracks 1–4 in the current scene; hold = clear that slot | recall presets 1–4 of the current bank (Clean / Crunch / Lead / Ambient by default) |
| BANK ▲ / ▼ | previous / next scene | preset bank up / down |
| FUNCTION 1 | undo layer; hold = redo | rec/play/overdub on the selected track; hold = undo |
| FUNCTION 2 | switch to FX | switch to LOOP |
| STOMP | stop selected track | Drive on/off |
| MODULATION | stop all | Chorus on/off |
| DELAY | launch selected scene | Delay on/off |
| REVERB | metronome on/off | Reverb on/off |
| TAP | tap tempo; hold = tuner | tap delay time; hold = tuner |
| Pedal | selected track volume | Wah |
| Toe switch | pedal ↔ overdub feedback | Wah ↔ Volume |

- A press fires on the press edge. A hold fires at 600 ms. Hold needs the switches set to **momentary** in FBV Control. The wizard detects switches set to toggle, warns, and disables the holds for those switches only.
- Mappings are stored per mode. The learn panel shows both modes on the board drawing, laid out in the physical three rows with the pedal on the right.
- In FX mode the actions target the live input chain, meaning the monitored input's track. Until the FX phase lands, the FX-mode actions exist as stubs that log "FX not built yet" in the UI.
- **Board diagram, available at any time.** A full-window overlay draws the physical Shortboard MkII: three rows with the pedal on the right, as in the "FBV footswitch modes" artboard. Each switch shows its printed label, its action in the current mode and its hold action. Pressed switches flash live, and the overlay shows the pedal position and toe-switch state. A LOOP/FX toggle previews the other mode without changing the board's real mode. It opens three ways: the "Board" button in the footer footswitch strip, the `B` key, and holding FUNCTION 2. Esc, `B` or the next FUNCTION 2 hold closes it. The overlay never blocks audio or footswitch actions. Its drawing is the same component the MIDI learn panel uses, so the two cannot drift apart.
- Tuner: holding TAP mutes the monitor output and shows a full-screen tuner (YIN pitch detection on a worker thread, fed by a lock-free tap of the input). The next TAP press exits it.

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
