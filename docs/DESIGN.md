# LoopMind — design (v0: the loop grid)

A minimal, cross-platform DAW built around one thing first: a **loop grid you can
record and overdub into in real time**, driven from a foot controller (Line 6 FBV)
while playing. Clip editing and arrangement come later.

## Stack

- **C++20 + JUCE 8** (pinned tag via CMake FetchContent), standalone GUI app.
- Builds with CMake + Ninja/MSVC on Windows, Xcode/Clang on macOS, GCC/Clang on Linux.
- Audio back ends: **ASIO** on Windows (Focusrite Scarlett 8i8 / 18i20 3rd gen ship
  ASIO drivers; WASAPI exclusive as fallback), CoreAudio on macOS, ALSA/JACK on Linux.
- No GitHub Actions workflows (Actions minutes are costly); build and test locally.

## Latency rules (non-negotiable)

1. The audio callback never allocates, locks, logs, or touches the file system or UI.
2. UI/MIDI → audio thread: commands through a lock-free single-producer FIFO
   (`juce::AbstractFifo`). Audio → UI: atomics / lock-free FIFO, UI polls at ~30–60 Hz.
3. All clip buffers are **preallocated** (per-slot max length, default 120 s at the
   device rate, configurable) when a slot is armed / project loads, never in the callback.
4. MIDI footswitch input is handled on the audio thread's timeline: MIDI events go
   through a `MidiMessageCollector`-style path and are applied at the start of the
   next block (or quantized); no round trip through the message thread.
5. **Record latency compensation**: recorded audio is written shifted by
   input + output latency reported by the device, plus a user calibration offset
   (ms) in settings, so overdubs line up with what the player heard.
6. Small buffer sizes are the default target (64–128 samples). The settings dialog
   shows the device-reported round-trip latency. Software input monitoring defaults
   to **on** for every track: the guitar (Focusrite Hi-Z instrument input) is heard
   through the track's input FX chain, so the interface's hardware Direct Monitor
   must be **off** in Focusrite Control (otherwise you hear the dry signal twice).
   Monitoring stays switchable per track.
7. Record latency compensation also adds the reported latency of the track's input
   FX chain (see "Input FX hook").

## Model

- **Tracks = rows.** Each track has: name, input channel(s) (mono or stereo pair from
  the interface), output pair, volume, pan, mute, solo, monitor on/off (default on),
  arm, Print FX (default on), and an input FX chain slot.
- **Scenes = columns** ("collections of loops"). Launching a column launches every
  clip in it and stops the other clips on those tracks.
- **Cell / clip slot** = track × scene. One clip per slot.
- Clip state machine: `Empty → ArmedRecord → Recording → Playing ⇄ Overdubbing →
  Stopped`, plus `Queued*` variants while waiting for the quantize point.
  The one-switch looper cycle (what a footswitch does by default):
  Empty: record → (press) play → (press) overdub → (press) play → …
  Stop and Undo are separate actions.
- **Undo/redo of the last overdub layer** per clip (keep the pre-overdub copy in a
  preallocated buffer).
- **Transport**: tempo (BPM), time signature, metronome (click on a chosen output pair,
  on/off, level), count-in (0/1/2 bars), quantize (off / beat / bar / loop).
- **Free mode** (default for live looping): if no clip exists yet, the first
  recording's length defines the master loop length (and sets tempo from a chosen
  bar count); later recordings snap to multiples of it.
  **Tempo mode**: loop lengths are whole bars at the set tempo.
- Overdub = sum new input into the existing clip at the playhead, wrapping at the
  clip end; optional feedback/decay (default 1.0).

## Footswitch control (FBV)

The target controller is a **Line 6 FBV Shortboard MkII**: USB class-compliant MIDI
(no driver), sending on **channel 1** by default. Its switch behaviour is set in
Line 6 "FBV Control" and can be **CC momentary** (127 on press, 0 on release) or
**CC toggle** (alternates 127 / 0 on each press). LoopMind never hard-codes its CC
numbers (they depend on FBV Control) and never drives its LEDs or display.

Controls: BANK ▲, BANK ▼, FUNCTION 1, FUNCTION 2, STOMP, MODULATION, DELAY, REVERB,
A, B, C, D, TAP (hold = tuner on the board), the expression pedal and its toe switch
(which flips Wah/Volume on the board).

- MIDI input device chooser (all devices can be enabled).
- **MIDI learn** for every action: press "Learn", press the footswitch, done.
  Maps CC, Note On, Program Change. Mappings persist (settings JSON).
- **Trigger mode** per discrete CC mapping: **press** (value > 63 is a press, ≤ 63 a
  release) or **any change** (every message on that CC is one press). Learn detects it
  automatically: if a release (≤ 63) follows within ~400 ms it is a momentary switch
  (press mode); if no release follows, or the first message is ≤ 63, it is a toggle
  switch (any-change mode), so a toggle never needs two stomps. The user can override
  the mode in the learn panel.
- **Continuous mappings** (expression pedal, toe-switch CC): selected track volume,
  master volume, overdub feedback, metronome level, and "Expression" (selected track
  volume or overdub feedback, flipped by an action). Values are smoothed on the audio
  thread (one-pole, ~15 ms) so there is no zipper noise.
- Discrete actions: Rec/Play/Overdub cycle on the selected slot, **direct track cycle**
  (cycle on track N in the selected scene, N = 1..8, also selects that track), Stop
  selected track, Stop all, Undo/Redo layer, Select prev/next track, Select prev/next
  scene, Launch selected scene, Toggle metronome, Tap tempo, Clear selected slot,
  Toggle expression target (hold / double-tap configurable later).
- **Setup wizard** (MIDI panel, "FBV Shortboard MkII" tab, drawn like the board):
  asks "Press BANK ▲", "Press BANK ▼", … one control at a time (Back / Skip / Cancel),
  captures CC + trigger mode for each (controls already mapped to other switches are
  ignored), then applies the default looper layout:
  - A, B, C, D: rec/play/overdub cycle on tracks 1–4 in the selected scene
  - BANK ▲ / ▼: previous / next scene
  - FUNCTION 1: undo layer · FUNCTION 2: redo layer
  - STOMP: stop selected track · MODULATION: stop all
  - DELAY: launch selected scene · REVERB: metronome on/off
  - TAP: tap tempo
  - Expression pedal: selected track volume; toe switch flips the pedal to overdub
    feedback and back (current target shown in the transport bar).
  Every slot shows its live mapping (and flashes when it fires) and can be re-learned
  or reassigned to any action.
- **Hot-plug**: on Windows the class-compliant driver can drop the FBV after
  sleep/resume or a USB replug. The message thread rescans MIDI inputs every 2 s,
  compares device lists, reopens wanted devices that came back, and shows the
  connection status in the transport bar and settings.
- Selected slot is highlighted on screen so the player sees what the feet target.

## Input FX hook (prepared for the FX phase)

Each track has a pre-record insert point:
`input → [InputProcessor chain] → monitor out + recorder`, with
`prepare(sr, maxBlock)`, `process(float* const*, numCh, n) noexcept` and
`latencySamples()`. The chain pointer is swapped with an atomic exchange; the old
chain is released on the message thread once the audio thread has started a new
block. **Print FX** (per track, default on) records the wet signal; when off the dry
input is recorded and loop playback (plus monitored input) runs through the chain.
The chain's latency is added to record latency compensation. No FX ship in v0.

## Grid UI (the loop editor)

- Rows = tracks, columns = scenes, header row of scene launch buttons, track
  header column (name, input, arm, monitor, vol/pan/mute/solo).
- Each cell shows state colour, a progress ring/bar of the playhead, and a
  mini waveform. Click = the one-switch cycle; right-click menu = clear, duplicate,
  halve/double length, rename, export WAV.
- Drag a clip to another cell = move; Alt/Option-drag = copy. Drop WAV/AIFF files
  from the OS onto a cell to import.
- Transport bar: play/stop, tempo, time sig, metronome, count-in, quantize,
  free/tempo mode, CPU and latency read-out.
- Keyboard shortcuts mirror the footswitch actions.

## Persistence

Project = folder: `project.loopmind` (JSON) + `audio/*.wav` (32-bit float).
Settings (audio device, MIDI mappings, calibration) in the user app-data folder.

## Later (not v0)

Single-clip editor (trim, fades, gain, reverse, time-stretch), arrangement
timeline, plugins (VST3/AU hosting), MIDI clips.
