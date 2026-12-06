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
6. Small buffer sizes are the default target. The settings dialog
   shows the device-reported round-trip latency. Software input monitoring defaults
   to **on** for every track: the guitar (Focusrite Hi-Z instrument input) is heard
   through the track's input FX chain, so the interface's hardware Direct Monitor
   must be **off** in Focusrite Control (otherwise you hear the dry signal twice).
   Monitoring stays switchable per track.

## Model

- **Tracks = rows.** Each track has: name, input channel(s) (mono or stereo pair from
  the interface), output pair, volume, pan, mute, solo, monitor on/off (default on),
  a shared FX stack, and optional scene-specific FX stacks.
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
- **Free mode** (the app's default; the "Free Loop" recording preset): every scene has
  its own loop length L and BPM, set by the scene's first loop (rule below).
  **Tempo mode** (the 4/4, 3/4, 6/8, 7/8 presets): loop lengths are whole bars at the
  set tempo, with quantize and count-in (the transport shows those menus only here).
- Overdub = sum new input into the existing clip at the playhead, wrapping at the
  clip end; optional feedback/decay (default 1.0).

### Loop length rule (Free mode, per scene)

```
 scene loop L (set by the scene's first loop; origin O = where it started)
 |<------- L ------->|<------- L ------->|<------- L ------->|
 O                   O+L                 O+2L                O+3L
 [ first loop: free length, press .. press => L, BPM ]

 later take in the same scene: span = start press .. close press,
 k = max(1, round-half-up(span / L))  (< 1.5 L -> 1, 1.5..2.5 L -> 2, ...)

 close before the k*L end (span 1.6 L -> k = 2):
          press (p = loop position)             close
          v                                     v
 |........xxxxxxxxxxx|xxxxxxxxxxxxxxxxxxx|xxxxxx~~~~~~~~|
 ^ anchor = boundary at or before the press      ^ keeps recording to anchor + k*L
   (silence before the press)

 close past the k*L end (span 1.2 L, started late -> k = 1): ends at the close press
          press                      close
          v                          v
 |........xxxxxxxxxxx|ooooooooooooooo
 |oooooooo/xxxxxxxxxx|   <- overshoot o wraps to clip index o (phase-locked):
          ^ 5 ms crossfade   fills the silent start, crossfades into the take

 same, overshoot shorter than the silent start:  |oooo\....xxxxxxx|  (last 3 ms faded)
 same, start occupied (take began on the boundary): |\xxxxxxxxxxxxxx|
          10 ms crossfade of the overshoot across the loop seam, the rest dropped
```

- The first loop in an empty scene is free length: press to press. It sets that scene's
  L and origin O, and its BPM from a bar count that lands in about 70–160 BPM at the
  current time signature (`TempoGrid::autoBarsForLength`).
- A later take in a scene that has L starts immediately and is phase-locked: its anchor
  (phase 0) is the scene boundary at or before the press (O + n·L), so audio played at
  loop position p is written at index p. The part of the first pass before the press
  stays silent (clip buffers are zero-filled). A scene that is not playing restarts its
  boundaries at the press (O = press).
- Close: span = samples from the take's start press to the close press (audio thread);
  k = max(1, round-half-up(span / L)), so being a little over still gives one loop and
  only 1.5 L or more gives two. The clip is anchor + k·L long.
  - Close before that end: the take keeps recording until anchor + k·L (a pending end on
    the exact sample).
  - Close past that end: the clip ends at k·L at once (capture stops at the close press,
    plus the latency tail). The overshoot (recorded past k·L) is folded into the clip
    start, phase-locked (overshoot offset o goes to index o): where the clip start is
    silent (a late take; silent start ≥ 5 ms) it fills it and crossfades into the take
    over 5 ms, or fades out over 3 ms if it ends inside the silence; where the start
    already holds the take it crossfades out over 10 ms across the loop seam and the
    rest is dropped (no stacked duplicate). The fold is O(n), so it runs on the message
    thread (`Engine::serviceWrap`) once the latency tail is in: it builds exact-length
    audio and undo buffers and the audio thread swaps pointers (`WrapInstall`), retrying
    if the clip was written meanwhile. Until then the slot is `wrapPending` (undo, halve,
    compaction and buffer swaps wait). The overshoot is only heard from the next pass, so
    the asynchronous fold is inaudible.
- Overdub is unchanged. Launching a scene while another plays waits for the playing
  scene's next boundary; launching a scene whose clips all already play makes it active.
- The active scene (last recorded / launched) drives the transport: `masterLength`,
  origin and tempo follow it, so the click follows the active scene. `TransportStatus`
  publishes `sceneLength[]`, `sceneBpm[]` and `activeScene` for the transport bar
  ("Loop 4.25 s · 113 BPM" or "free — first loop sets length") and the scene headers.
- Projects save `sceneLoops` ([{length, bpm}]). Older projects: each scene with clips
  gets L = its shortest clip (the first loop is the shortest in the usual workflow).
- Tempo mode keeps the bar grid: quantized start, whole bars, count-in.

## Footswitch control (FBV)

The target controller is a **Line 6 FBV Shortboard MkII**: USB class-compliant MIDI
(no driver), sending on **channel 1** by default. Its switch behaviour is set in
Line 6 "FBV Control". LoopMind ships the **LoopMind** board preset (`LoopMind.fbv`,
settings in `tools/fbv/LoopMind-profile.md`): every control sends a **momentary CC**
(127 on press, 0 on release) on channel 1, USB port 1, and LoopMind has that map built in
(`src/midi/FbvLoopMindProfile.h`), so the board works on first launch with no setup.
LoopMind never drives the board's LEDs or display.

Controls: BANK ▲, BANK ▼, FUNCTION 1, FUNCTION 2, STOMP, MODULATION, DELAY, REVERB,
A, B, C, D, TAP (hold = tuner on the board), the expression pedal and its toe switch
(which flips the pedal between its wah and volume positions), and PEDAL 2 (an external
expression pedal in the board's jack).

- MIDI input device chooser (all devices can be enabled). Over USB the board shows up
  as one MIDI In and **four MIDI Out ports** (Windows: "FBV Shortboard Mk II",
  "MIDIIN2 (FBV Shortboard Mk II)", ...); by default every control transmits on Port 1,
  channel 1, but FBV Control can route a control to any port. The input router drops a
  message that another port of the same device delivered with identical bytes within
  15 ms (`MidiDuplicateFilter`, on the MIDI device threads, never the audio thread), so a
  toggle or rec/play cycle never fires twice and cancels out. Repeats from one port and
  messages from other devices always pass.
- **MIDI learn** for every action: press "Learn", press the footswitch, done.
  Maps CC, Note On, Program Change and **MMC** (SysEx `F0 7F <id> 06 <cmd> F7`; Line 6's
  "FBV-Default" preset makes several switches, e.g. B, C, D, send MMC transport commands,
  which LoopMind used to drop). Mappings persist (settings JSON), and the settings file is
  rewritten after every learn and edit, not only at quit.
- **Built-in board profile, no wizard.** FUNCTION 1 CC20, FUNCTION 2 CC21, BANK UP CC22,
  BANK DOWN CC23, STOMP CC24, MODULATION CC25, DELAY CC26, REVERB CC27, A CC28, B CC29,
  C CC30, D CC31, TAP CC32, TOE SWITCH CC33, PEDAL in WAH mode CC34, PEDAL in VOL mode
  CC35, PEDAL 2 (external expression jack) CC36, all channel 1. The profile
  entries are not stored in the mapping table: `MidiMapping::factoryEntry` builds them
  (entry index `kFactoryBase + slot`), and a slot's built-in binding is active while
  that slot has no learned binding and no learned entry uses the same CC. A slot entry
  with an edited action but no captured binding keeps the built-in CC with the new action.
  Nothing opens by itself: if an FBV port sends something no mapping (nor the profile)
  understands, the status bar says "FBV is not on the LoopMind preset — load LoopMind.fbv
  in FBV Control". Settings are saved as `{ "profile": "loopmind-4", "entries": [...] }`;
  loading "loopmind-1" settings drops learned overrides of the pedal, its toe switch and
  any entry on ch 1 CC33–35 (learned while the volume pedal did nothing); later learned
  pedal mappings are kept, so only an explicit learn changes what the pedal does;
  the former plain-array format drops its board entries (learned for the old two-mode
  layout of that time and the FBV-Default preset) and keeps its generic mappings.
- **Trigger mode** per discrete CC mapping: **press** (value > 63 is a press, ≤ 63 a
  release) or **any change** (every message on that CC is one press). Learn detects it
  automatically: if a release (≤ 63) follows within 1.5 s it is a momentary switch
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
  Toggle expression target, FX preset 1–4 / bank up / down, undo-or-clear track 1–4,
  stomp switch, undo-or-clear the live track, next / previous preset, switch LOOPER / PEDALBOARD,
  stop all / play all, pedal wah ↔ volume, tap delay time. Action and continuous ids are
  persisted strings and the enums are append-only. Continuous "Pedal" (`LivePedal`) is
  described under the pedal below.
- **Two board modes, LOOPER and PEDALBOARD** (`BoardMode::Loop` / `BoardMode::Pedalboard`,
  `FbvPerformance::mode`). Tap FUNCTION 2 (`ToggleBoardMode`) to switch; hold FUNCTION 2
  (600 ms, `PlayStopAll`) to stop all or play all in either mode. The screen's **LOOPER |
  PEDALBOARD** switch in the top bar and the Tab key set the same engine mode; the
  message thread follows the engine each timer tick, so the board and the screen stay in
  sync. The mode is saved in the settings (`"boardMode": "looper" | "pedalboard"`). The
  **live track** is the selected track: the one whose FX you hear on the input and
  record through. Every mapping entry keeps one press and one hold action per mode
  (`target` / `loopHold`, `fxTarget` / `fxHold`).

  LOOPER:

  | Switch | Tap | Hold |
  |---|---|---|
  | A–D | track (or scene) 4·page+1..4: rec / close / overdub / play | undo that track's last layer, then clear (TRACKS) |
  | STOMP / MOD / DELAY / REVERB | quick effect on the live track (`StompSwitch`; default Drive 1, Drive 2, Delay, Reverb) | - |
  | BANK ▲ / ▼ | page A–D by four (`PageSwitchesUp/Down`) | BANK ▲: TRACKS ↔ SCENES (`ToggleSwitchMode`) |
  | FUNCTION 1 | add a track (`AddTrack`) | undo the live track's last layer |
  | FUNCTION 2 | switch to PEDALBOARD | stop all / play all |
  | TAP | delay time | tuner |

  PEDALBOARD (every switch a stompbox on the live track):

  | Switch | Tap (`StompSwitch`, default) | Hold |
  |---|---|---|
  | A / B / C / D | Drive 1 / Drive 2 / Phaser / Tremolo | - |
  | STOMP / MOD / DELAY / REVERB | Compressor / Chorus / Delay / Reverb | - |
  | BANK ▲ / ▼ | Auto-Funk / Whammy | next / previous preset (`NextPreset` / `PrevPreset`) |
  | FUNCTION 1 | `Cycle`: rec / close / overdub / play on the live track's slot | undo the live track's last layer, then clear (`UndoLive`) |
  | FUNCTION 2 | switch to LOOPER | stop all / play all |
  | TAP / pedal / toe | delay time / input volume or wah / VOL ↔ WAH | tuner |

  - **Stomp assignments** (`src/midi/BoardStomps.h`). A `StompSwitch` switch toggles the
    effect its mode assigns it in `Engine::stomps[mode][slot]` (lock-free atomics, read
    on the audio thread): codes 0–15 are the track-chain slots in chain order
    (`TrackSlot`), 16–19 the live track's user plugin inserts 1–4, −1 nothing. A chain
    code flips that slot's bypass in the live chain (`toggleBankEffect`); the Wah means
    the wah latch (on without the toe switch, the pedal moves it). A plugin code flips
    the insert through `FxInserts::toggleSlot` (live and replay instances share it); with
    no plugin there the message thread says so. Assignments are edited in the
    PEDALBOARD view and saved as `"boardStomps": { "looper": { "stomp": "drive1", ... },
    "pedalboard": { "a": "drive1", ... } }` (ids, so the enum order is free to grow).
  - **Preset ▲ / ▼** (`BoardController::stepPreset`): the factory presets, then the
    user's, wrapping; from a sound that is no preset, up starts at the first and down at
    the last. A preset is built and swapped on the message thread (a `UiRequest`); other
    tracks keep playing.
  - **Screen PEDALBOARD view** (`src/ui/PedalboardView`): replaces the grid and inspector
    while the mode is PEDALBOARD. It shows the live track's 16 chain slots in chain order
    and then its plugin inserts, each as a stompbox with an LED, up to four knobs (the
    MixerPanel parameter specs; choice parameters as menus) and the switch it sits on.
    A click toggles it (`BoardController::toggleStomp`); knob moves go through
    `BoardController::setStompParameter`. The header names the live track, preset and mode.
    The switch buttons under the board and each stompbox's badge reassign switches for
    both modes. It refreshes at 15 Hz, so board presses light it at once.
  - The FX banks of earlier versions (`RecallPreset1-4`, `Prev/NextPresetBank`, the
    engine's `boardBank`) stay inside the engine for user mappings only; no built-in
    switch reaches them.
  - **Mapping migration**: the settings profile is "loopmind-4". Entries from
    "loopmind-3" and older that still hold the former built-in action of a mode (press
    and hold) take the two-mode default; edited ones are kept.
  - A, B, C, D in TRACKS: tracks 4·page+1..4 of the scene (pressing one past the last
    track adds tracks). Empty → record; recording → close loop and play; playing →
    overdub; overdubbing → play (keep the layer). Every press makes that track live.
  - When a track becomes live with no FX stack of its own and no finished loop, it gets a
    copy of the previous live track's stack (`BoardController`, message thread, using
    `ProjectIO::liveTrackFx`): a second track keeps the same sound.
  - An effect switch toggles the bypass of that effect instance in the live chain on the
    audio thread (settings kept; `MixerFxStack::toggleEffect (type, instance)`). Every
    track carries the whole fixed track chain (FX_DESIGN.md "Track chain"), so nothing is
    ever inserted; a track with no live chain yet is switched by the message thread
    (`BoardController::switchEffect`). Drive 1 / Drive 2 are `driveInstance (0/1)`: Drive 14 dB / 18 dB,
    tone 4.2 / 4.8 kHz, levels −12.9 / −13.7 dB, measured on a DI guitar (DriveLevels):
    each alone ≈ unity (0 dB) against bypass and matched, both on ≈ +1.5 dB over one
    (the Tube Screamer model passes the lows clean, so the second stage adds level). The mixer labels them "Drive 1" / "Drive 2". The footer
    strip shows each switch's meaning in the current mode (stompboxes: name and ON / OFF).
  - FUNCTION 1 in LOOPER: add a track (`AddTrack`): a new empty track, live, monitoring,
    the remembered input, the previous live track's chain (copied by `BoardController`);
    nothing records, the transport is untouched; at 16 tracks a status message. Hold =
    undo the live track's last layer (redo stays on Ctrl+Y / Ctrl+Shift+Z).
  - A–D modes (`Engine::BoardSwitches`, one lock-free word; restored from and saved to
    the settings): TRACKS = the track cycle on tracks 4·page+1..4; SCENES = launch scene
    4·page+1..4 at the playing scene's loop end (`launchScene`), an empty scene becomes
    the selected scene; holds do nothing in SCENES. `Engine::switchPage` clamps each
    mode's page to what exists (tracks: the page holding the next new track; scenes:
    the last scene). The strip headline shows "LOOPER · A–D: TRACKS 5–8" /
    "LOOPER · A–D: SCENES 1–4" or "PEDALBOARD".
  - A switch whose hold is neither an undo of its own press (A–D, PEDALBOARD's FUNCTION 1,
    which take back the overdub their press started) nor the tuner (TAP) taps on release,
    only if its hold did not fire (`tapWaitsForRelease`): LOOPER's FUNCTION 1, FUNCTION 2,
    BANK ▲ and PEDALBOARD's BANK ▼. The rest act on the press edge.
  - TAP: always the live track's delay time (two taps up to 2 s apart, in ms, clamped to
    the Delay's range). It never switches the delay on or off and never sets the
    transport tempo; a stack with no delay gets one inserted bypassed holding the tapped
    time. Hold = tuner.
  - **Pedal** (`Continuous::LivePedal`, CC34 / CC35). The FBV's toe switch makes the
    pedal send CC34 (WAH) or CC35 (VOL); the CC that arrives sets the mode.
    - VOL (CC35; power-up default): an input volume pedal on the live track's input
      channel(s), applied in `renderTrack` before recording and before the FX: heel
      silent, toe unity, audio taper (`VolumeLaw::pedalToGain`, v²), smoothed per sample
      (~10 ms one-pole). Every track recording that input hears the swell.
    - WAH (CC34): engages the live track's wah (un-bypasses it and sets its position); a
      stack without a wah gets one inserted at the start of the chain (message thread).
      A CC35 arriving bypasses it again (unless the wah latch holds it).
    - The toe switch (CC33, `TogglePedalMode`) is only a hint: ignored within 300 ms of
      a pedal-CC mode change, so it never double-toggles; alone it flips the mode.
    - A Whammy that is on takes the pedal in either mode (its Pedal parameter); off, the
      pedal is VOL / WAH again. A switch assigned the Wah (the wah latch) keeps a wah engaged in VOL
      mode and the pedal drives it.
    - Root cause of "the volume pedal doesn't work": it used to write the selected
      track's `volume`, which in `renderTrack` scales only loop playback; live
      monitoring and the recorded input never passed through it. And the toe default
      started in the wah position.
    - The footer shows "VOL n %", "WAH n %" or "PEDAL: Whammy n %".
  - PEDAL 2 (CC36): live track output (loop) volume.
  - App open: track 1 is live with the factory "Clean" preset when the project is new,
    input monitoring on.
- **Hold-to-undo after a press that started an overdub.** A press acts on the press
  edge, so A on a playing loop starts an overdub at once; its copy-on-write would
  overwrite the undo copy of the layer the hold wants to undo. While that hold is still
  possible (600 ms), the engine saves every sample the new overdub changes (audio and
  undo, in buffers allocated in `prepare()`); the hold puts them back newest-first, then
  undoes the previous layer. The work at the hold is bounded by the hold window, never
  by the clip length; a release before 600 ms keeps the overdub.
- **Learn (optional)**, MIDI panel "FBV Shortboard MkII" tab, drawn like the board:
  each switch shows its built-in CC and can be re-learned or reassigned; "Learn every
  switch..." walks through all controls (Back / Skip / Cancel; controls already mapped
  to other switches are ignored); "Use the LoopMind preset" forgets all learned switches.
- **Hot-plug**: on Windows the class-compliant driver can drop the FBV after
  sleep/resume or a USB replug. The message thread rescans MIDI inputs every 2 s,
  compares device lists, reopens wanted devices that came back, and shows the
  connection status in the transport bar and settings.
- Selected slot is highlighted on screen so the player sees what the feet target.

## Track FX

The recorder writes the input before effects. Live monitoring follows the selected
scene's stack and uses a separate processor from loop playback. Each playing loop
follows its own scene's stack. The mixer and track header can bypass these paths
independently. A scene can use the shared track stack or define its own.

On a new take, Capture FX changes saves timing and effect settings alongside the
loop WAV. The loop can replay that motion through its own processor. Changing the
audio sample rate rescales effect event positions along with the recording.

**Frozen replay** (src/engine/EngineFreeze.cpp, `EngineConfig::freezeReplay`). A replay rack
costs as much as the live chain (NAM included), so a settled loop plays a wet render of
itself instead. Once a playing loop's key has been still for 300 ms, the message thread copies
the dry loop and hands it to a low-priority worker. The key is the clip buffer, its edit
generation, length, scene, layer gain, tempo, and the rack state or captured FX motion. The
worker renders it through its own `MixerFxPlayback` with the same host tempo. It renders 10 s
of loop passes first, so delay and reverb tails wrap the seam as they do live, then keeps the
next pass. The audio thread picks up the render by pointer exchange and crossfades from the
live rack over 50 ms. From then on it only reads the render at the loop's play index.

Any key change sends the loop back to the live rack (restarted, 200 ms crossfade) until it
settles again: a knob or the wah, an overdub, an undo, a region edit, or a tempo change. Old
renders go back to the message thread to be freed. Stopping or clearing the loop releases its
render. A track holds at most three renders: in use, ready, and in progress.

LFO effects repeat the one pass of modulation that was rendered. A frozen loop matches the
live rack to about -50 dB.

**Tracks with replay plugin inserts are never frozen.** A plugin's parameters and state are
not part of the key. Rendering through the replay instance off the audio thread is not safe
while the audio thread uses it, and a third offline instance per plugin would double the
plugin memory and could not follow its editor. These loops always replay live.

### Pedalboard effects

All zero latency, stereo-safe, allocation-free, saved with projects and presets,
edited in the mixer and captured by FX automation like the others.

- **Phaser** (after amp/cab): 4 or 6 first-order all-passes whose corner sweeps
  200 Hz–2 kHz (depth), with feedback and a stereo LFO offset; the 50 % slot mix makes
  the notches. Rate 0.05–5 Hz.
- **Tremolo** (after amp/cab): rate 0.5–15 Hz, depth, shape sine → square, free or synced
  to the scene tempo (1/2, 1/4, 1/8, 1/8T, 1/16; `InputProcessor::setHostTempo` each
  block), mono or stereo (right channel half a cycle later).
- **Auto-Funk** (before the amp): envelope filter. A peak follower (attack 0.5–50 ms,
  release 20–800 ms, sensitivity 0–40 dB) sweeps a state-variable filter (band or
  low-pass, up or down) between Low and High (100 Hz–6 kHz) with resonance Q 0.7–12.
- **Whammy** (first in the chain): two sin²-windowed grains read a short delay line at
  the pitch ratio; each new grain's start is aligned with the sounding one by
  correlation (±6 ms search). Modes +1 oct, +2 oct, −1 oct, −2 oct, +5th, +4th, −5th,
  detune (+15 cents blended with the dry signal) and dive bomb (−3 oct). Pedal: heel =
  no shift, toe = full interval, smoothed (tracking 1–200 ms). At the heel it outputs
  the dry input itself, so the dry path has 0 latency; the shifted path's nominal delay
  (about 16 ms) is shown in the mixer slot. No chain latency compensation.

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

## Audio device settings

- Every device change (type, device, sample rate, buffer, enabled inputs / outputs)
  arrives as a change message from the `AudioDeviceManager`; `audio::DeviceStateSaver`
  marks the settings dirty and saves once changes settle (250 ms). A failed write shows
  a status message.
- The saved XML is `audio::deviceStateToSave`: JUCE's explicit-choice state (device
  type, names, MIDI inputs) with the running device's rate, buffer and channel masks.
  JUCE only refreshes its own XML when a setup is applied as an explicit choice, so a
  rate or buffer changed in the driver's control panel (an ASIO reset, the selector's
  Control Panel button) was never saved and the next start reopened the old setup.
  A fallback device (the chosen one missing at startup) never replaces the choice.
- Startup passes that XML to `AudioDeviceManager::initialise`, which reopens exactly
  that rate, buffer and input mask.
- Remembered input: new tracks start on `lastTrackInput` whenever the device has it
  enabled, else the live track's, else the first enabled input (never a disabled one).
  When the device opens or changes, unused tracks follow it, and so do the app-open
  project's tracks with no clips until an input is picked or a project is opened.

## Instrument tracks and keyboards

- A track's source is an audio input or a built-in `Instrument` (src/instruments). The
  instrument is an `InputProcessor` swapped in like an FX chain (prepared on the message
  thread, retired after the audio thread moved on); it renders into the track's input
  inside the callback, so recording, overdub, quantise and FX are unchanged. Recording
  compensates output latency only (there is no input path). Voices: 16 plus 4 fading
  slots, stealing released then quietest notes; NaN guard and a soft ceiling per block.
- `MidiInputRouter` groups the ports of one physical device (`MidiDevices`), sends board
  ports (name contains "FBV") to the board path and every other port to `KeyboardHub`
  tagged with its device id. Neither path sees the other's messages.
- `KeyboardHub` (audio thread) keeps a profile per connected keyboard (up to 4): its
  `KeyboardLayout` (Oxygen 49, MiniLab 37, Generic; chosen from the port name) and learned
  map. Order of handling: learn, pads (to the pads track as notes 36 + pad), pad-bank
  program change, controls (faders / knobs with soft takeover, relative encoders,
  buttons), performance messages (to the device's tracks or the focus track; note-offs
  follow their note-ons), and the rest to learned board mappings only.
- Settings keep each keyboard's layout and map by device, the known MIDI inputs (a new one
  is enabled on hot-plug) and the last instrument.

## Third-party plugins

User VST3 (Windows, macOS) and AU (macOS) effects and instruments, hosted in src/plugins
(details: docs/FX_DESIGN.md "Third-party plugin hosting"). The engine only knows
`FxInserts` (src/engine/FxInserts.h): per track a live and a replay insert set run at three
points of the fixed chain (pre-amp, post-cab, end); buses and outputs run theirs after
their stack. Sets are swapped like chains, the replay set's latency joins the track's record
compensation, and a plugin instrument is just another `Instrument` in the track's
instrument slot, played through `KeyboardHub` like the built-in ones. Scanning runs in a
child process (`--plugin-scan`); crashes and hangs are blacklisted.

## Persistence

Project = folder: `project.loopmind` (JSON) + `audio/*.wav` (32-bit float).
Settings (audio device, MIDI mappings, calibration) in the user app-data folder.

## Later (not v0)

Single-clip editor (trim, fades, gain, reverse, time-stretch), arrangement
timeline, MIDI clips, CLAP / LV2 plugins.
