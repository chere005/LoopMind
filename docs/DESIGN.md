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
  the interface), output pair, volume, pan, solo, monitor on/off (default on) and sends. What it
  is and how it sounds (mute, audio or instrument, instrument, FX) is each scene's own.
- **Scenes = columns** ("collections of loops"). Launching a column launches every
  clip in it. Only one scene can play. A clip or scene launch stops the previous scene
  at the launch sample. Arming a recording takes over immediately, closing previous
  takes and cancelling pending starts and mutes outside the destination scene.
- **Mutes are per scene.** Each scene remembers which tracks it mutes
  (`Engine::sceneMutes`, kMaxTracks × kMaxScenes atomics). `TrackParams::mute` is the
  active scene's (the one the transport follows): whatever sets it (press, M, header, MIDI)
  sets it for that scene (`syncSceneMutes` each callback). When another scene becomes active
  (`activateScene`, on its launch sample, or at once when arming a take), every track takes
  that scene's mute with the usual 10 ms fade. A beat / bar-timed press lands in the scene
  that asked (`muteScene`). The message thread reads `Engine::sceneMuted` and writes through
  `setSceneMute` / `setSceneMutes` (commands). A scene added, or a track added, starts
  with each track's mute as it is; Duplicate scene copies the column, Duplicate track the
  row, Merge / a stack in place unmutes the target in that scene only, a merge into a new
  scene copies the column (the merged loop's track heard). The project saves each track's
  `"sceneMutes"` (one bool per scene) beside `"mute"` (the active scene's); a file without it
  mutes in every scene what `"mute"` muted, as before.
- **Track state is per scene** (`Engine::SceneCell`, `src/model/SceneState`). A track can play an
  instrument in one scene and record its input in another. Per scene: the kind (an instrument in the
  slot, or none), the instrument with its macros, pads bank, performance pan, On switch and MIDI
  input, its FX with their switches, its plugins, and the loops' own playback stack.
  - `TrackParams`, the live chain and the instrument slot hold the active scene's, as `mute` does.
    `activateScene` stores what the outgoing scene has and loads the incoming one's on the launch
    sample (`storeSceneState`, `loadSceneState`): atomics and pointers only, no allocation. The
    instrument that leaves fades out over 10 ms (`kInstrumentFadeSeconds`, `takeInstrument`); its
    FX fade over 5 ms (`kLoopDeclickSeconds`).
  - A launch that closes a take leaves the last of it still to arrive (the record latency). Where both
    scenes play the same instrument, the track sounds as the scene it leaves until that is recorded,
    then takes the new scene's settings (`soundScene`, `soundWaits`, `settleSceneSounds`).
  - A track has one live chain and one replay rack. The FX values are applied to them in place.
    Scenes of a track with the same built-in sound share one instrument, so it rings over the change;
    scenes set alike share their plugin instances until one of them is edited.
  - The message thread reads and writes any scene through `sceneValues`, `getSceneInstrument` and the
    `setScene...` functions; `stateScene()` is the scene whose state is live. `ProjectInfo::trackFx`,
    `playbackFx` and `trackMidiInputs` follow it (`SceneStates::follow`, each UI tick).
  - An added scene starts with each track's state as it is, an added track is the same in every
    scene, Duplicate scene copies the column, Duplicate track the row, a merge into a new scene the
    column. Loops copied, merged, exported or moved to the Multitrack are printed with the state of
    their own scene. A Multitrack item keeps the name, colour and kind its loop had then: its title is
    the loop's own name, else its instrument or track and its scene (`SongModel::sourceTitle`).
  - The project saves `"sceneStates"` per track when its scenes differ: null (audio), `{"sameAs": n}` or
    the keys an instrument track has. The track's own keys hold the active scene's, which is what an
    older LoopMind plays. A file without it gives every scene the track's saved state.
  - **MON follows the kind.** A track has one MON as an audio track and one as an instrument track
    (`monitorOfKind`), and one audio track per input holds the MON. When the holder becomes an
    instrument (a scene launch, a keyboard's press, an undone pedal take), the MON goes to the track
    it had it from, else the selected one on that input, else the lowest. When it is an audio track
    again it takes the MON back. If nobody monitored the input before a pedal's press, nobody does
    after its undo. `Engine::settleMonitors` works this out with atomics only, on the launch sample
    for a scene change. A project opens in its first scene, so it saves the switches as they are
    there (`savedMonitor`).
- **The device that starts a take decides its kind** (`Engine::PressSource`). Only a press that starts
  a take in an empty cell counts. A foot controller (all MIDI on the board path) makes the track an
  audio track in that scene (`applyPressKind`), recording the input chain from the press. A keyboard
  (its track buttons, learned controls and the computer keyboard's 1 to 8) makes it an instrument
  track there. An instrument the cell has stays; else the message thread gives it a copy of the
  keys' instrument, else this track's from the nearest scene, else the nearest any track has, else
  the default sound (`SceneStates::giveKeysInstrument`). Other sources record what the track is. A
  take that is undone or cancelled gives the scene back what it had (`undoPressKind`,
  `keepSceneState`), and a keyboard bound to the track the sound came from goes back to it. A
  keyboard's press also drops the cell's playback stack: it was set for loops that are not there.
- **Cell / clip slot** = track × scene. One clip per slot.
- Clip state machine: `Empty → ArmedRecord → Recording → Playing ⇄ Overdubbing →
  Stopped`, plus `Queued*` variants while waiting for the quantize point.
  The one-switch looper cycle (what a footswitch does by default, `Engine::cycle`, shared
  by A–D, Space / the record button, number keys, board keys, a grid click):

  | State | Press, press mode MUTE (default) | Press, press mode OVERDUB (1.1.0) |
  |---|---|---|
  | Empty | arm / record (count-in, phase-locked rules); unmutes the track when it starts | arm / record |
  | ArmedRecord | cancel | cancel |
  | Recording | close and play (take rounding) | close and play |
  | Playing | mute the track (`TrackParams::mute`), 10 ms linear fade; the loop runs on in phase | overdub |
  | Playing, muted | unmute, 10 ms fade in, at the sample it would be playing | overdub |
  | Overdubbing | finish the layer, play | finish the layer, play |
  | Stopped | `requestPlay` (launch quantisation, in sync); unmutes the track when it starts | `requestPlay` |
  | Playing, stop pending | cancel the stop | cancel the stop |

  `Engine::pressMode()` (atomic): **LoopMind ▸ Board** (`BoardStrip::boardMenu`, MUTE / OVERDUB)
  sets it and `Action::TogglePressMode` (learnable; LOOPER hold BANK ▼ until 5.1.0) flips it;
  `AppSettings::pressMode` keeps it.
  `MuteTiming` (settings: Instant / Next beat / Next bar) schedules a press's mute at
  `TempoGrid::ceilToGrid (pos, beat or bar)` (`muteAt`, applied on its sample in
  `renderTrack`; a second press before it cancels; Stop all cancels). Overdub is reached
  from the clip menu (`Command::Type::Overdub`: playing → overdub, overdubbing → play).
  The mute is the mixer's M: `prepareLoopMix` no longer folds mute into `audible` (solo
  only); `renderTrack` multiplies the loop sum by a per-track linear ramp (`muteGain`,
  `kMuteFadeSeconds` = 10 ms), so M, the press, the board strip, the grid cell (MUTED)
  and the track header show one state, and a muted track stays silent when soloed.
  A press's mute (and the unmute when a loop starts) is the active scene's, or the scene
  whose loop it starts: other scenes keep theirs (see "Mutes are per scene").
  Stop and Undo are separate actions.
- **Undo/redo of the last overdub layer** per clip (keep the pre-overdub copy in a
  preallocated buffer).
- **Transport**: tempo (BPM), time signature, metronome (click on a chosen output pair,
  on/off, level), count-in (0/1/2 bars), quantize (off / beat / bar / loop).
- **Click track**: the metronome shown as a track (`Engine::clickTrack`). It is not one of the 16
  tracks, holds no loops and records nothing. While it exists the click is on or off per scene
  (`ClickTrack::mutes`), can be soloed and panned; its level and first output are the metronome's.
  A click that is heard in the active scene (`clickOn`) holds that scene's timeline: a loop started
  or recorded there with nothing else playing joins the click's grid. Where the click is muted, it
  starts from its own top. That is read when the loop starts; launching a scene never starts, stops
  or moves anything because of the click. Deleting the click track, or starting a new project,
  leaves the metronome as the click button showed it. A count-in clicks whatever is muted
  or soloed. The project saves it as `clickTrack`; `metronome` stays the active scene's switch,
  which is what an older LoopMind plays.
- **Free mode** (the app's default; the "Free Loop" recording preset): every scene has
  its own loop length L and BPM, set by the scene's first loop (rule below).
  **Tempo mode** (the 4/4, 3/4, 6/8, 7/8 presets): loop lengths are whole bars at the
  set tempo, with quantize and count-in (the transport shows those menus only here).
- Overdub = sum new input into the existing clip at the playhead, wrapping at the
  clip end; optional feedback/decay (default 1.0).
- **Click in the Multitrack** (`ClickTrack::songMute`, `clickTrack.songMute` in the project): one
  mute for the song. While the song plays and the Multitrack is the target, or nothing else runs,
  `renderMetronome` takes its beats from the song position on the ruler's grid; otherwise from the
  looper's. There is always one clock, so never two clicks, and a song click that is muted does not
  bring the looper's back. The top bar's click button uses `setSongClickOn`, which adds
  the track when there is none and leaves the scenes' click as it was. The switch in the row uses
  `setSongClickEnabled`: off also sets `songMute`, so the audio side knows only the mute, and
  `ClickTrack::songOff` (`clickTrack.songOff`, written only when set) folds the row; anything that makes the
  click heard again clears it. The count-in is the looper's. The row (`SongView::clickArea`) is always there and is
  not a lane: no arm, FX, menu or drops, and it does not scroll. Exports remove the click track.
- **Stems** (`ProjectInfo::equalStems`, the root's `equalStems`): while it is on, a Save that has finished
  renders the state it wrote with `ProjectExport::keepEqual` into the project's `Stems` folder
  (`MainComponent::startStems`; an autosave does not). Every file has `SongLayout::stemsLength`: the bar
  line at or after the last item's end, plus a bar for the effects to ring out. The length is derived,
  so it follows edits, tempo and rate; the takes keep their own. Lane mutes and solos are left out, item
  mutes count. The files replace the last run's by name, and only files listed in `stems.txt` are ever
  replaced or removed. Nothing is written while a take is unread. Quitting waits for them once (a second
  quit skips them), and an update's restart waits too.
- **Multitrack lanes** are reordered by `SongModel::moveTrack`: items, unread takes, arms and the
  selection follow their lane, and MON stays on the lane that has it. The undo step stores which lane moved where, so later fader moves stay.
- **One armed lane per input.** `SongModel::setArms` writes every change of the arm mask that could put
  two armed lanes on one input. It uses MON's overlap test (`Engine::songSharesMonitorInput`), and counts
  all instrument lanes as one source because `KeysHost::songPerformance` plays every armed one. The lane
  the player armed, added or gave another input wins. A lane that undo or redo brings back loses to one
  armed now. The engine itself accepts any mask.
- **Stop and go to the beginning** (`SongView::stopAndReturn`: the top bar's button and Home).
  `SongPlayer::returnTarget` picks the place. `SongPlayer::returnTo` moves the playhead on the audio
  thread once the stop has faded out, and after a running take has its last samples, so the take
  ends as an ordinary punch-out.

### Track slots

The 16 tracks are slots: slot 4 is "track 5", what the board's second-page A and a keyboard's
fifth track button address. A slot can be unused, so tracks 1 and 5 exist without 2 to 4
(`TrackSlots` in Types.h: `count`, the last used slot + 1, and an `unused` mask below it;
`Engine::trackSlots`). An unused slot has no loops, MON, solo or instrument, so it is silent, and
the grid, the mixer and the selection skip it. The engine renders and monitors used slots only (and
a removed track until it has faded out). The project saves it as `{ "unused": true }` in
`tracks`, which an older LoopMind shows as a plain empty track. A project without that key has every
track up to `numTracks`.

- A new project has an audio track in slot 1 and an instrument track (the default sound) in slot 5,
  in every scene (`ProjectIO::installDefaultTracks`).
- **Add audio track** (also FUNCTION 1 and the learned "Add track (live, not recording)" action) takes the lowest unused slot. **Add
  instrument track** takes the lowest from 5 up, else the lowest at all. A board switch or a
  keyboard's track button on an unused slot adds that very track and starts its take.
- Removing a track frees its slot; the others stay on their switches. A track with no loops goes
  at once, with the transport running; one with loops goes through the undo history.
- **Reorder** (dragging a header): `ProjectHistory::moveLoopTrack` captures the project as an undo
  step does, permutes everything that names a track over the same used slots, and applies the
  result. That moves all a track owns, as it is what saving and undo carry. Applying stops the
  transport, so a reorder is refused while it runs. The Multitrack keeps its arms, selection and MON;
  the items in its undo steps follow the tracks (`SongModel::looperTracksMoved`).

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
  stop all / play all, pedal wah ↔ volume, tap delay time, aim the pedal at the wah /
  Whammy / Drive 1 gain / delay time (`AimPedal*`). Action and continuous ids are
  persisted strings and the enums are append-only. Continuous "Pedal" (`LivePedal`) is
  described under the pedal below.
- **Two board modes, LOOPER and PEDALBOARD** (`BoardMode::Loop` / `BoardMode::Pedalboard`,
  `FbvPerformance::mode`). Tap FUNCTION 2 (`ToggleBoardMode`) to switch, in both modes;
  hold FUNCTION 2 or BANK ▲ (600 ms) toggles the scene switch in LOOPER (`ToggleSceneSwitch`; TAP stops /
  plays all there) and records
  on the live track in PEDALBOARD (`Cycle`, below). The screen's **LOOPER |
  PEDALBOARD** switch in the top bar and the Tab key set the same engine mode; the
  message thread follows the engine each timer tick, so the board and the screen stay in
  sync. The mode is saved in the settings (`"boardMode": "looper" | "pedalboard"`).
  **The board's sound actions have one target: the input chain** ("Input FX and track FX"
  below): the "INPUT FX · sound" headline, preset recalls and steps, effect and plugin
  switches, TAP delay, the VOL / wah / whammy / GAIN / DLY TIME pedal and the tuner. No track
  is ever the target, whatever is selected (5.0; before, a "live input track" was). Where this
  section still says "the live track" for a sound action, read the input chain. Loop and mixer
  actions stay on the selected track (`Cycle`, `Undo`, `UndoLive`, `StopTrack`, the track
  fader pedals). Every mapping entry keeps one press and one hold action per mode
  (`target` / `loopHold`, `fxTarget` / `fxHold`).

  LOOPER:

  | Switch | Tap | Hold |
  |---|---|---|
  | A–D | track 4·page+1..4: rec / close / mute / unmute (OVERDUB: overdub / play) | undo that track's last layer, then clear (TRACKS) |
  | STOMP / MOD / DELAY / REVERB | launch or select scenes 1–4 (`StompSwitch`, on the release) | recall presets 1–4 on the current page (`PagePreset1-4`) |
  | BANK ▲ / ▼ | page A–D by four (`PageSwitchesUp/Down`, on the release) | BANK ▲: scenes switch immediately or at loop end (`ToggleSceneSwitch`, as FUNCTION 2); BANK ▼: redo the selected track's layer (`Redo`, `Engine::undoLayer (sel, sel, true)`). Neither pages (5.1.0) |
  | FUNCTION 1 | add a track (`AddTrack`) | undo the live track's last layer |
  | FUNCTION 2 | switch to PEDALBOARD (on the release) | scenes switch immediately or at loop end (`ToggleSceneSwitch`) |
  | TAP | stop all / play all (`PlayStopAll`, on the release) | tuner |

  PEDALBOARD: the player's Logic Pro pedalboard on the same Shortboard
  (github.com/chere005/FBV-Logic, docs/assignments.md and docs/layout.svg), as close as
  LoopMind allows. Every switch but FUNCTION 2 is a `StompSwitch`: a stompbox on the live
  track or a pedal target (sticker = the Logic label):

  | Row | Switch | Sticker | Tap (`StompSwitch`, default) | Hold |
  |---|---|---|---|---|
  | back | BANK ▲ | GAIN | aim the pedal at Drive 1's drive | next preset (`NextPreset`) |
  | back | FUNCTION 1 | WHAMMY | aim the pedal at the Whammy (on; the wah off) | undo the live track's last layer, then clear (`UndoLive`) |
  | back | FUNCTION 2 | LOOPER | switch to LOOPER (`ToggleBoardMode`) | the live track's press cycle (`Cycle` → `Engine::cycle`): rec / close / mute / unmute (OVERDUB: overdub / play) |
  | middle | BANK ▼ | DLY TIME | aim the pedal at the delay time, 100–800 ms | previous preset (`PrevPreset`) |
  | middle | STOMP / MOD / DELAY / REVERB | TREM / CHORUS / DELAY / REVERB | Tremolo / Chorus / Delay / Reverb (on the release) | recall presets 1–4 on the current page (`PagePreset1-4`) |
  | front | A / B / C / D | AUTO FUNK / PHASER / COMP / DRIVE 2 | Auto-Funk / Phaser / Compressor / Drive 2 (on the press) | - |
  | front | TAP | DRIVE 1 | Drive 1 (on the release) | tuner |
  | | pedal / toe | | input volume (VOL) or the pedal target (WAH) / VOL ↔ WAH | - |

  Deliberate differences from the Logic board, and why:
  - **FUNCTION 2 stays the mode switch** (Logic: WAH). One tap on FUNCTION 2 changes mode
    the same way in both modes, so the player never has to remember which mode the board
    is in to get out of it. The wah needs no switch: the toe switch's WAH position plays it
    whenever no other target is aimed (and a switch can be given the "Pedal: Wah" target).
  - **Recording is HOLD FUNCTION 2** (1.1.0: FUNCTION 1, now WHAMMY). The hold fires
    exactly 600 ms after the press, sample-accurate (`FbvPerformance::fireDue` splits the
    block at the deadline), so a take's start and close are both 600 ms late by the same
    amount: the loop length is exactly press to press and the take keeps its phase (the
    phase-locked recording rules handle the late start like any late take). It is the same
    press cycle as A–D (`Engine::cycle`), so it mutes / unmutes or overdubs by the press mode. The
    alternative, no recording in PEDALBOARD, would make overdubbing over a solo sound two
    mode switches away; a tap on the same switch still goes to LOOPER, and its hold only
    fires on a deliberate 600 ms hold, so neither gesture can be mistaken for the other.
    Stop / play all moved out of PEDALBOARD (it is TAP in LOOPER since 3.8.0).
  - **Hold BANK ▲ / ▼ to step through presets**: GAIN / DLY TIME act on the release, only when the
    hold did not fire, so there is no conflict.
  - A stompbox with a hold (STOMP–REVERB, BANK ▲ / ▼, FUNCTION 1, TAP) switches on the release (only if
    the hold did not fire), so a hold never switches it as well; the others switch on the
    press. TAP's DRIVE 1 therefore costs the time the foot is down; the tuner stays on HOLD TAP.

  - **Pedal targets** (`PedalAim`: Wah, Whammy, Gain, DelayTime; `FbvPerformance::pedalAim`,
    an atomic the audio thread sets; `Engine::aimPedal`). What the pedal's WAH position
    plays: the wah by default, or what a GAIN / WHAMMY / DLY TIME switch aimed it at.
    Pressing the aimed target again releases it (back to Wah). WHAMMY switches the Whammy
    on (at the pedal's position) and the wah off; Wah (the "Pedal: Wah" target) switches
    the Whammy off. GAIN and DLY TIME only aim: the effect's on / off stays on its own
    switch; the wah is bypassed while either is aimed (`setPedalWah` and `aimPedal` only
    engage it with Wah aimed). In `applyContinuous (LivePedal)`: a Whammy that is on owns
    the pedal in both positions unless GAIN / DLY TIME is aimed (as in Logic, GAIN leaves
    the Whammy where it is); in the WAH position GAIN sets Drive 1's Drive (0–36 dB,
    linear over the travel) and DLY TIME the Delay's Time (100 + 700·v ms, written like a
    TAP, so the last of the two wins); VOL stays the input volume; WHAMMY aimed on a
    track whose Whammy is off leaves the wah out. All of it runs on the audio thread with
    no allocation; a `UiRequest` (`kPedalAimEffect`) lets the message thread keep the
    project's copy of the chain in step and show a status line (with no live stack yet it
    switches the chain's Whammy on). The aim is also a plain action (`AimPedalWah` ...),
    so a generic MIDI or keyboard mapping can aim the pedal, and the screen posts it.

  - **Stomp assignments** (`src/midi/BoardStomps.h`). A `StompSwitch` switch toggles the
    effect its mode assigns it in `Engine::stomps[mode][slot]` (lock-free atomics, read
    on the audio thread): codes 0–15 are the track-chain slots in chain order
    (`TrackSlot`), 16–19 the live track's user plugin inserts 1–4, 20–23 the pedal
    targets (`aimPedal`), 24–27 the preset page slots, 28–31 scenes 1–4, −1 nothing. A chain
    code flips that slot's bypass in the live chain (`toggleBankEffect`); the Wah means
    the wah latch (on without the toe switch, the pedal moves it). A plugin code flips
    the insert through `FxInserts::toggleSlot` (live and replay instances share it); with
    no plugin there the message thread says so. Assignments are edited in the
    PEDALBOARD view and saved as `"boardStomps": { "layout": "logic-scenes", "looper": { "stomp":
    "scene1", ... }, "pedalboard": { "a": "autoFunk", "bankUp": "pedalGain", ... } }` (ids,
    so the enum order is free to grow). Settings without `"layout"` are 1.0.2–1.1.0's: a
    PEDALBOARD switch still on its 1.1.0 default (`legacyPedalboardDefault`) takes the
    Logic default, an edited one is kept.
  - **Preset ▲ / ▼** (`BoardController::stepPreset`): the factory presets, then the
    user's, wrapping; from a sound that is no preset, up starts at the first and down at
    the last. A preset is built and swapped on the message thread (a `UiRequest`); other
    tracks keep playing.
  - **Screen PEDALBOARD view** (`src/ui/PedalboardView`): replaces the grid and inspector
    while the mode is PEDALBOARD, drawn like the board: five columns by three rows of
    footswitches (back BANK ▲ / FUNCTION 1 / FUNCTION 2, then the live track and preset
    where the board's display is; middle BANK ▼ / STOMP / MOD / DELAY / REVERB; front
    A / B / C / D / TAP), and the pedal at the right. Each switch shows its name badge
    (click: what it does, any chain slot, plugin insert, pedal target or nothing), its
    sticker (`BoardStomps::sticker`), LED, hold, and up to four knobs of its effect (the
    MixerPanel parameter specs; choice parameters as menus; GAIN / DLY TIME only the
    parameter the pedal moves). FUNCTION 2 shows LOOPER and its hold (click: LOOPER). The
    pedal shows VOL / WAH, "→ target" and its value (`BoardController::pedalReadout`) and
    the treadle position. Effects on no PEDALBOARD switch (a WHAMMY target counts as the
    Whammy's switch) sit in a compact rack strip below with their knobs; their "+" badge
    puts them on a switch. A click on a switch or rack effect does what the switch does
    (`BoardController::toggleStomp`; a pedal target posts its `AimPedal*` action); knob
    moves go through `BoardController::setStompParameter`. LOOPER's quick switches are
    buttons at the bottom. It refreshes at 15 Hz, so board presses light it at once.
  - The FX banks of earlier versions (`RecallPreset1-4`, `Prev/NextPresetBank`, the
    engine's `boardBank`) stay inside the engine for user mappings only; no built-in
    switch reaches them.
  - **Mapping migration**: the settings profile is "loopmind-10" (5.1.0). From "loopmind-9" and
    older: a LOOPER BANK ▼ still on its built-in pair (`PageSwitchesDown` tap, `TogglePressMode`
    hold) takes HOLD `Redo`; a LOOPER BANK ▲ still on `PageSwitchesUp` with no hold takes HOLD
    `ToggleSceneSwitch`. An edited tap or hold stays; a learned CC stays. "loopmind-9" (3.8.0): from "loopmind-8" and
    older: a PEDALBOARD A–D hold still on its own `PagePreset` (the loopmind-8 default) is
    dropped; a STOMP–REVERB entry whose press in a mode is still `StompSwitch` and whose hold
    there is none gains `PagePreset1-4`; a LOOPER TAP still on `ToggleSceneSwitch` becomes
    `PlayStopAll` and a LOOPER FUNCTION 2 hold still on `PlayStopAll` becomes
    `ToggleSceneSwitch`. Edited holds and taps stay. "loopmind-7" and older: a default BANK ▲
    LOOPER hold (`ToggleSwitchMode`) goes. The old preset buttons in "logic-presets" become scene buttons. Edited assignments remain in place. Entries from
    "loopmind-3" and older that still hold the former built-in action of a mode (press
    and hold) take the two-mode default; "loopmind-4" (1.0.2–1.1.0) entries whose
    PEDALBOARD press and hold are still the first PEDALBOARD layout's (FUNCTION 1 `Cycle` /
    `UndoLive`, FUNCTION 2 hold `PlayStopAll`, TAP `TapDelay`) take the Logic layout's;
    edited ones are kept.
    A "loopmind-4" or "loopmind-5" BANK ▼ still on its built-in page-down tap with no
    LOOPER hold gains `TogglePressMode` (then `Redo` by the loopmind-10 rule); an edited one keeps its own.
  - A, B, C, D in TRACKS: tracks 4·page+1..4 of the scene (pressing one whose slot is
    unused adds that track). Empty → record; recording → close loop and play; playing →
    mute; muted → unmute (press mode OVERDUB: playing → overdub; overdubbing → play,
    keep the layer). Every press makes that track live.
  - A new, selected or removed track never changes a sound: nothing is copied between tracks
    (the 4.x carry-over, `audioFxBeforeInstrument` and `wantsAudioSound` are gone). A track
    given an instrument gets the instrument's chain; "Back to an audio input" clears that
    chain and the track's plugins, and the track records its input again.
  - An effect switch toggles the bypass of that effect instance in the input chain on the
    audio thread (settings kept; `MixerFxStack::toggleEffect (type, instance)`). The chain
    is the whole fixed track chain (FX_DESIGN.md "Track chain"), so nothing is
    ever inserted; with no chain installed yet the message thread switches it
    (`BoardController::switchEffect`). Drive 1 / Drive 2 are `driveInstance (0/1)`: Drive 26 dB / 32 dB,
    tone 3.6 kHz, levels −14.6 / −15.2 dB, measured on a DI guitar (DriveLevels):
    each alone ≈ unity (0 dB) against bypass and matched, both on ≈ +1.5 dB over one
    (the Tube Screamer model passes the lows clean, so the second stage adds level). The mixer labels them "Drive 1" / "Drive 2". The footer
    strip shows each switch's meaning in the current mode (stompboxes: name and ON / OFF).
  - A track a keyboard adds (`Engine::trackButton`: a keyboard's track button or the computer
    keyboard's 1–8 on an unused slot; `KeysHost::action`: NextTrackOrNew)
    takes the keys' instrument: the engine marks the `AddTrack` request with `keysTrack`, the
    track the keys play (`KeyboardHub` focus, when it holds an instrument), and the message
    thread (`BoardController`) gives the new track a copy (`ProjectIO::takeKeysInstrument`:
    instrument, macros, slot switch, FX with their live settings, plugins, the FX
    switches). A MIDI input the keys' track is bound to moves to the new track: a keyboard plays
    every track bound to it (`KeyboardHub::deviceTracks`), so a copied binding would sound both.
    Another track bound to the same keyboard (a layer) keeps its binding. Removing the new track
    drops the binding with it (`trackRemoved`); it does not return to the old track. Until the copy is in (`keysWait`) the
    track reads silence, never its board input; a take started at the press keeps its start
    and becomes the instrument's take when the instrument arrives (`adoptKeysInstrument`:
    instrument latency, stereo, not printed, FX capture, its MIDI from there on). Notes played before it arrives (a
    UI tick, ~30 ms) still sound on the keys' track and are not in the take. When the keys play no
    instrument, the new track gets the default sound (`UiRequest::keys`). It never takes the board
    input's MON: the audio track that has it keeps it. The FBV, the FCB and **Add audio track**
    never do this.
  - FUNCTION 1 in LOOPER: add a track (`AddTrack`): a new empty track, selected, monitoring,
    on the board input (`Engine::addTrack` puts it there, whatever input it waited on: it records the input chain);
    nothing records, the transport is untouched; at 16 tracks a status message. The Loops
    pane's **Add audio track** button posts the same action, and a track switch on an unused slot
    (`Engine::cycleTrack`) sends the same `AddTrack`
    request (`instance` 1: it records at once), so every new audio track is selected, has its
    MON switched on through `setTrackMonitor` (also when no track held its input, e.g.
    beside an instrument track). The input chain's sound is not touched. Hold =
    undo the selected track's last layer (redo: HOLD BANK ▼, Ctrl+Y / Ctrl+Shift+Z). The A–D
    hold undoes through `undoOrClear`, which first takes back the overdub or mute its own press
    started (`restoreTentativeDub` / `restoreTentativeMute`, restoring `canRedo` as it was) and
    then `undoLayer`: the press selected that track, so HOLD BANK ▼ redoes that very layer. A
    one-layer clear is not an undo and has no redo.
  - The optional learned action `ToggleSwitchMode` still switches A–D modes (`Engine::BoardSwitches`, one lock-free word; restored from and saved to
    the settings): TRACKS = the track cycle on tracks 4·page+1..4; SCENES = launch scene
    4·page+1..4 at the playing scene's loop end (`launchScene`), an empty scene becomes
    the selected scene; holds do nothing in SCENES. `Engine::switchPage` clamps each
    mode's page to what exists (tracks: the page holding the next new track; scenes:
    the last scene). The strip headline shows "LOOPER · A–D: TRACKS 5–8 · MUTE" /
    "LOOPER · A–D: SCENES 1–4 · OVERDUB" (the press mode last) or "PEDALBOARD".
  - A switch whose hold is neither an undo of its own press (A–D, which take back the
    mute or overdub their press started) nor the tuner (TAP) taps on release, only if its
    hold did not fire (`tapWaitsForRelease`): LOOPER's FUNCTION 1, FUNCTION 2 and
    BANK ▲ / ▼ (so a BANK hold never pages). A `StompSwitch` with any hold does too (STOMP–REVERB in both modes: a LOOPER scene
    launches on the release through `launchScene`, with the scene switch timing as before;
    PEDALBOARD BANK ▲ / ▼, FUNCTION 1,
    TAP), and so does a `ToggleSceneSwitch` or `PlayStopAll` tap with a hold (LOOPER TAP).
    The rest act on the press edge (PEDALBOARD A–D since 3.8.0).
  - TAP in LOOPER (2.5.0): toggles the Scene switch setting (`Action::ToggleSceneSwitch`: At loop
    end <-> Immediately), on the release like a switch with a hold; hold = tuner. The two-tap
    delay time (`Action::TapDelay`) is gone from LOOPER (a mapping can still use it); settings
    saved before 2.5.0 with TAP on it move to the toggle (profile loopmind-7).
  - 3.8.0 swaps LOOPER's TAP tap and FUNCTION 2 hold: TAP stops / plays all (`PlayStopAll`, on
    the release, so holding TAP for the tuner never stops anything; a TAP that dismisses the
    tuner does nothing else), HOLD FUNCTION 2 toggles the scene switch (`ToggleSceneSwitch`)
    and the mode stays. PEDALBOARD is unchanged (profile loopmind-9 migrates the old defaults).
  - 3.8.0 moves the preset holds (`PagePreset1-4`, preset 1–4 of `BoardController::presetPage`)
    from PEDALBOARD A–D to STOMP / MOD / DELAY / REVERB in both modes. In LOOPER the hold
    recalls the preset on the live track and launches no scene; a tap launches the switch's
    scene (or switches its effect / preset) on the release. PEDALBOARD A–D switch on the press.
  - 3.9.0 names the preset holds and marks the current one. `PresetPage` (`src/model/PresetPage.h`,
    header only, shared with the Pedalboard plugin) maps the preset list, a page and the current
    preset's index to the four switches' list indices and names and the switch (0–3) holding the
    current preset; `BoardController::presetSlots()` caches it (rebuilt by `update()`, a recall,
    paging and a list reload, so the views read it at no cost). Every hold line reads "hold: Clean"
    ("hold: preset 3" for an empty slot), and the switch whose hold recalls the live track's preset
    reads "hold: ▶ Clean" on a gold pill (`PedalboardPaint::drawHoldLine`, the presets strip's gold):
    the PEDALBOARD view's tiles in both modes, the footer strip and the full board
    (`BoardSwitchText::presetMarked`), the plugin's tiles. The gold pill sits on the hold line, so it
    never reads as an effect's LED / outline or a scene's PLAYING. The view's display shows the
    preset's name in gold and "▶ hold REVERB" (LOOPER: at the right of the preset line), or "on page 2"
    when the preset is on another page than the switches recall; then no switch is marked.
  - Behringer FCB1010 (2.5.0, `Fcb1010Profile.h`): channel 2, Program Change 0-9 and CC 27 / 7,
    entries `MidiMapping::kFcbBase + row` of the built-in profile (never saved). It is on the
    audio interface's MIDI In, a port of any name: `MidiInputRouter` sends such a message
    (`isFootControllerMessage`) to the engine instead of the keys. Its two pages live in
    `Engine::fcbPages()`, apart from A-D's.
  - **Pedal** (`Continuous::LivePedal`, CC34 / CC35). The FBV's toe switch makes the
    pedal send CC34 (WAH) or CC35 (VOL); the CC that arrives sets the mode.
    - VOL (CC35; power-up default): an input volume pedal on the board input, applied in
      `renderBoardInput` after the board trim and before the input chain: heel
      silent, toe unity, audio taper (`VolumeLaw::pedalToGain`, v²), smoothed per sample
      (~10 ms one-pole). Every track recording the board input records the swell. It does
      not scale an instrument track or another input (5.0).
    - WAH (CC34): engages the input chain's wah (un-bypasses it and sets its position); a
      stack without a wah gets one inserted at the start of the chain (message thread).
      A CC35 arriving bypasses it again (unless the wah latch holds it).
    - The toe switch (CC33, `TogglePedalMode`) is only a hint: ignored within 300 ms of
      a pedal-CC mode change, so it never double-toggles; alone it flips the mode.
    - A Whammy that is on takes the pedal in either mode (its Pedal parameter) unless GAIN
      or DLY TIME is aimed (pedal targets above); off, the pedal is VOL / WAH again. A switch assigned the Wah (the wah latch) keeps a wah engaged in VOL
      mode and the pedal drives it.
    - Root cause of "the volume pedal doesn't work": it used to write the selected
      track's `volume`, which in `renderTrack` scales only loop playback; live
      monitoring and the recorded input never passed through it. And the toe default
      started in the wah position.
    - The footer shows "→ VOL n %", "→ WAH n %", "→ WHAMMY n %", "→ GAIN x dB" or
      "→ DLY TIME n ms"; the stomp switches their stickers ("AUTO FUNK ON", "PEDAL → GAIN").
  - PEDAL 2 (CC36): live track output (loop) volume.
  - App open: the input chain plays the saved default sound, else the factory "Clean"
    preset; track 1 monitors and records it.
- **Hold-to-undo after a press that started an overdub.** A press acts on the press
  edge, so A on a playing loop starts an overdub at once; its copy-on-write would
  overwrite the undo copy of the layer the hold wants to undo. While that hold is still
  possible (600 ms), the engine saves every sample the new overdub changes (audio and
  undo, in buffers allocated in `prepare()`); the hold puts them back newest-first, then
  undoes the previous layer. The work at the hold is bounded by the hold window, never
  by the clip length; a release before 600 ms keeps the overdub.
  In press mode MUTE the press mutes at once instead; the hold first puts the track's mute
  (and any pending grid change) back as it was before the press (`TentativeMute`), then
  undoes or clears as before. A release before 600 ms keeps the mute.
- **A longer hold after a press that started a recording** (`Engine::recordHoldSeconds`,
  1.5 s by default; Settings: Record hold to undo, 0.6–3 s). The press still acts on its edge, so the take (or its arming) starts exactly where it
  did; only the hold that would drop it moves: `pressStartedRecording` compares the slot the
  hold undoes before and after the press (Empty → ArmedRecord / Recording; a SONG pad with no
  take running: a punch-in), and the board path pushes the pending hold's deadline back
  (`FbvPerformance::delayHold`), `Engine::trackButton` (the keyboard's track buttons, the
  computer keyboard's 1–8) its own. Every other hold stays at `kHoldSeconds` (600 ms):
  closing a take, a press on a loop (mute / overdub: their tentative saves are sized for
  600 ms), the preset, tuner and scene holds, the KeyStep's tap-and-hold button (its tap
  fires on the release, so it never starts a take under the hold).
- **Learn (optional)**, MIDI panel "FBV Shortboard MkII" tab, drawn like the board:
  each switch shows its built-in CC and can be re-learned or reassigned; "Learn every
  switch..." walks through all controls (Back / Skip / Cancel; controls already mapped
  to other switches are ignored); "Use the LoopMind preset" forgets all learned switches.
- **Hot-plug**: on Windows the class-compliant driver can drop the FBV after
  sleep/resume or a USB replug. The message thread rescans MIDI inputs every 2 s,
  compares device lists, reopens wanted devices that came back, and shows the
  connection status in the transport bar and settings.
- Selected slot is highlighted on screen so the player sees what the feet target.

## Input FX and track FX

Full note: docs/INPUT-FX.md.

**The looper has one effects chain: the input chain** (`Engine::setInputChain`, a
`MixerFxStack` holding the whole fixed track chain, plus `setInputInserts` for its user
plugins). It sits on the board input (`Engine::setBoardInput`, a channel or a stereo pair)
and before the looper, like a pedalboard into a hardware looper:
board input → board trim → VOL pedal → chain and plugins → the tracks.
`renderBoardInput` runs it once per chunk, before the tracks. Every audio track whose input
is exactly the board input takes that output as its input: it monitors it and records it, so
**loops record wet** and nothing done to the chain later changes a recorded loop. An audio
track on another input records and monitors that input dry. Audio tracks have no chain, no
replay rack and no plugins of their own; their clips are `printedFx`.

Everything the FBV and the on-screen board do (presets, effect and plugin switches, TAP
delay, the pedal's VOL / WAH / WHAMMY / GAIN / DLY TIME, the tuner) acts on the input chain
and never on a track. Selecting, adding or removing a track never changes a sound.

Record compensation of a board track adds the chain's and its plugins' latency
(`recordLatencyFor`, `boardLatencySamples`), so a wet take lands on the loop grid where the
dry one did. A board take is stereo (a mono guitar keeps a stereo chorus or reverb).

**An instrument track keeps FX of its own** (`setTrackChain`, `setTrackInserts`), and records
what is heard through them: `renderTrack` runs the instrument through its live chain, its plugins
and its performance pan, and the monitor, a take, an overdub and a tail all take that signal.
Nothing changed afterwards is heard in the loop.
- The FX run with MON off too, so a take does not depend on it. In Multitrack they rest unless
  the track captures or waits to (`liveWanted`). FX nobody listens to any more run on with silence
  until they have rung out (`drainTrackFx`), so no old echo sounds in the next thing played. A
  device restart does not end that: a hosted plugin keeps its history over one at the same rate.
- A chain or plugin set replaced under a sounding instrument fades to the dry sound (5 ms), is
  swapped, and fades in again (`takeTrackFx`); so does Live FX when it is switched.
- **Performance pan** (`TrackParams::playPan`): left `min(1, 1 - p)`, right `min(1, 1 + p)`, exact
  at the centre. The mixer's pan moves the track's loops and is never recorded. An instrument
  that replaces another (a scene launched) starts at its own pan; the one fading out keeps its own.
- The tail (the ring-out recorded over the loop start) ends after 0.1 s of silence, 2.5 s with a
  delay, a reverb or a plugin on, and at once (80 ms fade) when the pan, a knob or an effect is
  turned: that is not the sound the take was played with.
- A loop where an instrument plays has two channels; a mono one gets them (`serviceMonoClips`),
  so an overdub keeps its stereo.
- Loops of older versions were dry; a project that has them renders them when it is opened (format 4),
  and every clip installed in the engine is final. Replay FX, Replay captured moves and the frozen
  replay below have no loop left to play.

**Multitrack lanes are unchanged**: per-track chain and plugins (docs/SONG-TRACKS.md).

**Scenes have no chains of their own** any more (4.x `sceneFx`). A project that had them has
those loops printed on migration.

**Frozen replay** (src/engine/EngineFreeze.cpp, `EngineConfig::freezeReplay`), instrument
tracks' dry loops only. A replay rack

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
  halve/double length, rename, export WAV, Copy loop / Paste loop.
- Drag a clip to another cell = move; Alt/Option-drag = copy. A move never loses a loop:
  the source is cleared (and loses its name) only once the copy is in and only if it did not
  change meanwhile; otherwise, and for a loop stack that would land on an audio track as one
  printed loop, the move becomes a copy and the status line says so. Drop WAV/AIFF files
  from the OS onto a cell to import. Drag a scene header onto a cell = a loop stack
  (below).
- Transport bar: stop and go to the beginning (Multitrack only), play/stop, tempo, time sig, metronome, count-in, quantize,
  free/tempo mode, CPU and latency read-out.
- Keyboard shortcuts mirror the footswitch actions.

## Audio device settings

- Every device change (type, device, sample rate, buffer, enabled inputs / outputs)
  arrives as a change message from the `AudioDeviceManager`; `audio::DeviceStateSaver`
  marks the settings dirty and saves once changes settle (250 ms). A failed write shows
  a status message.
- The saved XML is `audio::deviceStateToSave`: JUCE's explicit-choice state (device
  type, names) with the running device's rate, buffer and channel masks.
  JUCE only refreshes its own XML when a setup is applied as an explicit choice, so a
  rate or buffer changed in the driver's control panel (an ASIO reset, the selector's
  Control Panel button) was never saved and the next start reopened the old setup.
  A fallback device (the chosen one missing at startup) does not replace the choice by running.
  It does when the player picks it, or applies a rate, buffer or the low-latency profile to it in
  Audio Settings: JUCE makes every setup applied there the explicit choice.
- Startup passes that XML to `AudioDeviceManager::initialise`, which reopens exactly
  that rate, buffer and input mask. The device opens before `DeviceStateSaver` exists and
  JUCE drops a change message nobody listens to, so the saver starts dirty: what actually
  opened (a driver that refused the saved rate) is saved once it settles (5.1.0). A settled
  change whose `deviceStateToSave` text equals the last one saved writes nothing (a failed
  reconnect attempt every few seconds would otherwise rewrite settings.json each time).
- **Reconnect** (`audio::AudioReconnect`, 5.1.0; `MainComponent::timerCallback` ticks it,
  message thread only). The target is JUCE's explicit choice (`createStateXml`). Healthy =
  the chosen type and names run and the engine's `blocksProcessed` advances. Lost = no callbacks
  for 2 s while "running" (a dead driver object), or not running for 500 ms: a failed ASIO reset
  (not open, "playing") or a fallback in its place. The 500 ms (`downMs`) are for separate input
  and output devices: JUCE's combined device closes and restarts about 100 ms later on a rate,
  buffer or device event. A retry closes the dead object (or the fallback) and calls
  `setAudioDeviceSetup (lastGood, false)`: the rate, buffer and masks that last ran (else the
  saved state), never as an explicit choice, so neither the fallback JUCE opened nor a failure reaches
  the settings; a failure restores the fallback. An open that succeeds is not "back" yet: it stays
  lost until a callback arrives, has 2 s for that, and a silent one is retried on the pacing
  below (no fallback plays meanwhile). Nothing runs while Audio Settings is open
  (`paused`), or once another driver type was picked there. A type that
  lists no device at all (the interface was the PC's only Windows Audio endpoint) makes JUCE move
  to a type that lists something, ASIO for example; that is a loss, also while a device of that type plays, and
  the attempt first moves back with `setCurrentAudioDeviceType (type, false)`. A new explicit choice restarts it for that
  choice. A pick in Audio Settings that fails to open leaves no device while JUCE still names
  the former choice: at the window's close the former one is not reopened (`standDown`)
  until a choice runs or a new one is made. Pacing (`Timing`): an absent device its own type
  no longer lists (Windows Audio) is not opened; the other types' endpoints that vanished with
  it ("companions") stand in for it: while they are missing, blind retries every 5 min, and
  any endpoint arriving (or the type listing it again) tries at once; without companions every
  2 s for a minute, then every 15 s; an attempt that took t ms waits at least 30 t (an absent
  ASIO unit's open can hold the message thread ~3 s: about 3 % of the time).
- **Two identical interfaces** (limitation). A device is chosen by name, the only identity JUCE
  gives. With two of one model JUCE numbers the duplicates in list order: on macOS "X" becomes
  "X (1)" and "X (2)", so plugging in the second one makes the chosen name disappear (the
  interface counts as lost, and connects again when the names are as they were or when it is
  picked in Audio Settings); on Windows Audio the first stays "X", and which of the two that is
  can change.
- **MIDI inputs are not part of it.** `MidiInputRouter` opens its ports through an
  `AudioDeviceManager` of its own that never opens an audio device. JUCE's
  `setMidiInputDeviceEnabled` rewrites the manager's explicit choice from what runs at that
  moment, so on the app's manager a fallback became the choice (and was saved) as soon as a MIDI
  input opened. For the same reason the saved device state holds no `MIDIINPUT`:
  `AppSettings::load` takes the ones 5.0 wrote out of it (JUCE would reopen them on that manager
  at start and after an unplug) and adds a name its own lists (`midiInputs`, `knownMidiInputs`)
  never saw to the wanted ones. A wanted port that is listed but failed to open is tried again at
  each change of the MIDI device list (`planMidiRescan`), not at every scan.
- **Clips at another rate.** A device at another sample rate (a fallback too) stops the transport
  and converts every clip and Multitrack take as soon as the stop has applied
  (`audio::ClipRateChange`, `ProjectIO::convertClips`, `SongModel::rescale`). It does not wait
  for a lost interface: what is recorded then is at the new rate. New project and Open clear a
  pending conversion.
- **A device that opens silent** applies no engine command, so the conversion stays pending. Until
  it has run, `Engine::clipRate()` (not `getSampleRate()`) is the rate of every clip, take and loop
  length: save, export, imports, drops and stem splits use it, so a save is complete and an import
  is converted with the rest. The engine stops any start while it is pending (a press queued in
  the silence would record at the device's rate). The conversion also waits until installed clips
  are in their slots, and a save until the converted ones are (`loadPending`). An import, drop or
  stem split that was running across the conversion is refused. A copied loop keeps its rate and is
  refused at another one (`LoopStacks::Clipboard`); copied song items are rescaled at the paste
  (`SongClipboard`).
- **What a conversion costs.** A brief dropout to a fallback at another rate converts there and back. Beyond two
  resamplings (a lower rate also drops what lies above its half; Multitrack takes are
  interpolated linearly) that loses: the undo / redo layer of every Looper clip, the members of a
  loop stack (it stays as one printed loop), the Multitrack's undo history, and the take that was
  recording is cut at the stop. Layer counts, exact loop periods, recorded effect changes and
  the printed flag are kept. Files on disk change only on Save. Dropouts to a fallback at the
  clips' rate, or with no fallback (ASIO), convert nothing.
- **Status** (`audio::DeviceStatus`): "Audio interface lost: … (playing through … meanwhile)",
  "Audio interface back: …", naming the device its type no longer lists when input and output
  are separate. The status line is one text, so a lost / back message, a clip conversion of the
  last 5 s and the missing Input FX input's note are shown together; the note is asked for at
  each message, after the channel names are refreshed, so "back" never carries an old one. The
  transport bar's latency text reads "Reconnecting …".
- Remembered input: `lastTrackInput` is the board input after the last pick in an input menu.
  A fresh project's board input (app open, New project) is `lastTrackInput` whenever the device
  has it enabled, else the board input, else the first enabled input (never a disabled one).
  New tracks start on the board input (INPUT-FX.md). When the device opens or changes, the
  app-open project's tracks with no clips follow the remembered input until an input is picked
  or a project is opened, unless the board input is missing or disabled on that device; unused tracks wait on the board input. A board input the device
  lacks or has disabled (at open or at a device change) is kept, like a fallback device never
  replaces the chosen one: nothing moves and the status line says so
  (`ProjectIO::boardInputNote`, INPUT-FX.md). A device change that arrives while a duplicate waits for its grid change is
  applied once the duplicate is in (`MainComponent::applyDeviceInputs`).

## Merging a scene (SceneMerge)

`src/model/SceneMerge.{h,cpp}`: the scene menu's "Merge scene to one loop" and "Duplicate scene as one loop". Three steps so the slow one runs on a worker: `prepare` (message thread: reads and copies each audible loop, its replay stack for that scene as an `Engine::ReplayPrint`, the gains), `render` (any thread: `Engine::finishReplayPrint` per loop, then the sum), `commit` (message thread: re-checks each loop's `gen`, installs, clears, names, mute / solo). Nothing runs on the audio thread but the engine's own queued `Install` / `Clear` / `Launch` / `SetSceneLoop`.

- Length = the scene's longest loop (its exact period is kept); a shorter loop is added again every `exactLength` samples. Free mode: the new scene is given the original's L and BPM back with `SetSceneLoop` (install alone would set L to the merged clip's length).
- Level and pan: each loop is scaled by its track's level and balance relative to the target track's (the first track with a loop), because the clip plays on that track and its fader and pan apply again. A target whose fader or pan is below 0.05 (about -26 dB on a side) cannot be divided out: in place it goes back to 0 dB, centre; a duplicate lets the level through as it is. A muted target (or one a solo silences) is unmuted in that scene (and soloed when a solo is active) in place, so the merged loop is heard; the duplicate scene copies the original's mutes with the target track unmuted.
- Replay effects: every loop is printed through its own replay stack (what the SONG view prints for a dragged-in loop) and the result is installed with `printedFx`, the flag an older printed take carries, so the target track's replay rack is skipped for it. The alternative, printing the target dry and leaving its rack on, would run that rack over a mix of the other tracks. Overdubs on the merged clip are heard without replay effects, as on any printed take.
- Not undoable: LoopMind has no scene-level undo (Clear scene and clip moves are not undoable either) and a clip's undo buffer holds overdub layers only; the in-place merge asks first and the duplicate keeps the original.

## Loop stacks

Sean, 2026-12-12: "add copy loop and dragging a scene to a single loop track similar to the collapsing behavior in multitrack.. but it just becomes a single track square.. it takes the level that each track had, and can also be expanded to adjust each loop level similar to the stacked track as well".

A loop stack is a scene folded into one loop cell, the LOOPER's form of the SONG view's scene stack (SONG-TRACKS.md).

- **Making one.** Drag a scene header (not an empty scene) and drop it on a cell. Leaving the grid still drags it into SONG. Dropped on a cell in the scene's own column, the scene collapses in place after a confirmation: its loops become the stack's members and leave their tracks. Dropped elsewhere, the stack is a copy and the scene stays as it is: an empty cell takes it, an occupied one asks "Replace clip?" (the grid's rule for every drop), a recording one refuses. `LoopStacks::prepareDrop` / `renderDrop` (import thread) / `commitDrop`, like SceneMerge.
- **Members and levels.** `SceneMerge::prepare` with `Options { targetTrack = the drop's track, keepSilent }`: every loop of the scene, printed through its track's replay effects for that scene (`SceneMerge::printSource`, layers averaged), with its track's fader and pan. A loop that was muted or silenced by a solo comes in muted. The mix is SceneMerge's (the same `addRepeating`, the same gains against the target's fader and pan when the stack is made: `refLeft` / `refRight`), so a stack and "Duplicate scene as one loop" of the same scene are equal sample for sample (test `LoopStackDrop`). The length is the longest member; shorter ones repeat on their own period. In place, the target's fader / mute follow SceneMerge's in-place rules and the stack keeps playing if the scene was.
- **The cell.** The clip is the mix, installed with `printedFx` (the target's replay rack does not run again) and `ClipBuffer::stackTag`. To the engine it is one loop: launch, stop, mute, the press cycle, FBV and keys, scene follow, Merge scene, Duplicate scene as one loop, drag into SONG (it arrives as one item, its mix), the target track's fader, pan, output and live effects. The cell shows a stack mark (three tiles, the member count, a triangle) and each member's waveform as a strip in its source track's colour.
- **Expanding.** Click the mark (or the menu's Expand stack) to open a drawer under the cell, one row per member: source track name and colour, volume (the track fader law), pan and M, the SONG stack's member controls. The row grows by the drawer; the view state is not saved.
- **A member edit.** `LoopStacks::setMember` bumps the stack's revision. The grid renders the new mix on its import thread (`renderMix`, the members' audio is shared and never changes) and `Engine::fadeSwapClip` installs it: a `FadeSwap` command swaps the clip's buffers in place (state, anchor and phase unchanged) and crossfades from the old buffer over 10 ms with the loop-region fade (`startRegionFade`, `retireAfterRegionFade`). Nothing is mixed live on the audio thread and it allocates nothing. One render per stack at a time; a refused swap (the clip changed meanwhile) renders again.
- **Following the clip.** `LoopStacks::service` (each UI tick) binds a posted mix once the slot shows its tag, gives a copy of a stack's clip (Alt-drag, move, Duplicate, Duplicate scene, compaction) its own copy of the stack, and drops the stack of a cleared or replaced cell. An edit of the audio (overdub, Fix loop region, Halve / Double length, an undo) or a device rate change makes it a plain loop, with a status message.
- **Not undoable**, like the grid's other clip edits (SceneMerge); nothing is lost by a collapse, the members live in the stack.
- **Project file.** A stack's clip entry carries `"stack": { refLeft, refRight, sourceScene, members: [{ name, sourceTrack, file, length, exactLength?, volume, pan, mute }] }`, the members as their own WAVs next to the clip's. The format version stays 1: the key is additive. A LoopMind older than 3.7.0 ignores it and plays the clip's WAV, the mix, as a plain printed loop; if it saves the project, the stack's members are dropped and their WAVs are left in the audio folder.

## Copy loop

The cell menu's **Copy loop** keeps an independent copy of the loop (its audio, length and exact period, layer count, recorded effect changes, printed flag, name; a stack with its members); **Paste loop** installs it on any cell, which then plays it through its own track. Cmd/Ctrl+C and Cmd/Ctrl+V do the same on the selected cell in Loops. An occupied cell asks "Replace clip?", a recording one refuses. Option-drag already copies a loop (a plain drag moves it). Not undoable, like the other clip edits.

## Monitoring (one track per input)

`Engine::setTrackMonitor` / `setSongTrackMonitor` (a track's MON on turns it off on every other track with the same `inputChannel` and `stereoInput`; instrument tracks never conflict), `setTrackInput` (the input menus: a free input starts monitoring, a monitored one is not taken over) and `enforceMonitorRule` (called by `service()` and at the end of a project load: the selected track keeps an input, else the lowest track). `service()` also moves MON to a newly selected track from the track that holds its input. The audio thread's `computeMonitorOwners` stays as the safety net (each channel is heard once). When the track holding an input's MON stops recording it (-Track, or it becomes an instrument track), `Engine::monitorSuccessor` hands MON to a track that stays on that input (the selected one, else the one it had the MON from, else the lowest). Back to an audio input: off stays off when the player had it off; else the selected track takes the input back, any other follows `setTrackInput`. UI and board code never store the flag directly (a test greps for it).

A monitored instrument is scaled by its track's volume and pan in `renderTrack` (smoothed, up to +12 dB; mute and solo still affect only the loops); the guitar's live input is not. Presets carry `trimDb`, applied before the instrument's output knee, so a velocity-100 triad lands near the monitored guitar (the pianos are peak-limited and stay a few dB under). The master level uses the track law (`VolumeLaw`, 0 dB in the middle, +12 dB at the top) in the transport bar's OUT slider, the mixer's Master strip, fader 9, and the project file.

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
  follow their note-ons), and the rest to learned board mappings only. System messages
  (clock, start / stop, system reset) from keyboards are dropped. Each message carries its
  port number: a layout's DAW port (Oxygen MKV: MIDIIN2, Mackie transport notes) only
  drives controls bound to that port and never reaches an instrument; other extra ports are
  ignored. Buttons may be bound by (CC, value) (the Oxygen MKV fader buttons); their doubled
  press / release message is paired into one press. A layout may carry a second factory map
  (the Oxygen MKV's other measured Preset-mode preset: F1 / F2 = CC 33 / 34, B1 / B2 = CC 49 / 50
  momentary; nothing else of it is measured). The map in use follows the keyboard's map choice
  (Keys view, Pads & mapping > Keyboard preset; saved as "mapChoice"): Auto, or one map for good,
  which detects nothing. On Auto a control message only one map binds settles that map, from not
  known or from another map (the Dec 14 preset: B1 / B2; the Dec 5 preset: any fader, fader button
  or knob but K2 / K3). Nothing else changes it: a message no map binds (CC 7 / 10 / 91, an
  unmeasured control; bank select not even that) only marks the map as lacking it, and one two maps read
  differently (CC 33 / 34: Dec 5 K2 / K3, Dec 14 F1 / F2) cannot tell them apart, so with the Dec 5
  map in use the Dec 14 faders 1-2 turn K2 / K3 until B1 / B2 is pressed. While no map is known such a
  message acts only where the maps agree. The map found is saved ("preset", "altControls") and
  learning goes into the active map. "Learn this keyboard" (Keys view,
  Pads & mapping) steps through the faders and fader buttons, then optionally the knobs and other
  main-port buttons, taking the first fitting message per control (momentary press / release, or
  one CC with a value per button); it saves a learned map per device ("learnedMaps", up to
  `KeyboardHub::kMaxKeyMaps` maps in all), found from what arrives by the same unique-message rule.
  With more than one map the Keys view shows which one is in use and how it was chosen (and the main
  window, briefly, when it changes), naming a control that settles the map from any known preset (one
  whose message, in every map, only that map binds: the Oxygen's B1), or the pick when there is none.
  Pads that share the keys' channel and
  notes (Oxygen MKV) start as keys until pad mode is turned on (the pads menu, or a pad
  learn). A saved map older than its layout's `mapVersion` keeps its targets and takes the
  new default bindings and pads.
- Settings keep each keyboard's layout and map by device, the known MIDI inputs (a new one
  is enabled on hot-plug) and the last instrument.

## MIDI editing

Sean, 2026-12-18: "building the ability to modify midi after the fact both for loops and for tracks".

An instrument take keeps what was played, so its notes can be edited after the take, on a Loops cell or a Multitrack item. The loop is always the audio: its effects, plugins, pan and every knob move are in it as they were heard. An edit of its notes is a new recording of the loop, through the sound its track has now.

- **Capture.** `KeyboardHost::delivered` reports every message `KeyboardHub` hands a Loops instrument; `Engine::captureLoopMidi` keeps those that land in the track's take or overdub window, at the clip index their sound is written to (`recordLatency` less the time a note takes to sound, `soundLatencyFor`: the instrument's, its FX's and its plugins' latency), with the layer that records them and the note-offs owed to keys struck inside it. Controllers away from rest when a take or layer starts (a sustain pedal already down, bend, mod wheel: `MidiControllerState`) go in at its first sample; a pedal released after the window keeps its distance from the window's end, so what it held rings past the loop end as it did. Multitrack instruments report from `songPerformance` (`captureSongMidi`, on the take's own axis, the track's latency head skipped). Events go through a lock-free FIFO (`popMidiCapture`, `midiCaptureDrops`); nothing allocates on the audio thread.
- **What the notes do not describe.** `Engine::findMidiGaps` reports it with a `Gap` event for the take or layer it is in (`MidiGap`, src/midi/MidiGaps.h). *Other audio*: something sounded just before a take or a layer began and the track's last note-on is no note of this loop (or of this very layer); an overdub was recorded without an instrument, or the instrument left while it recorded; capture messages were dropped; a redo was kept whose notes are gone. *Faded layers*: feedback under 100 % while a layer was written. A loop of an older project with more than one layer *may* hold other audio. `LoopMidi::gapLayer` keeps the first layer of each, so undoing that overdub clears it; `MidiClip::gaps` carries them through copies, the project undo and the project file.
- **Model.** `MidiClip` (src/model/MidiClip.h): notes (start, length, pitch, velocity, channel, layer), other messages (sustain, bend, wheel), the length, the preset id (none for a plugin), its macros and the input trim the take was played at, and what its audio holds beside the notes. A loop's notes start inside `[0, length)`, and a note held past the end rings on over the start, as the loop sounds. `MidiTakes` binds a cell's MIDI to its clip with `ClipBuffer::midiTag`, the loop stack pattern: copies (Alt-drag, move, Duplicate, Paste) take a copy, Double length doubles the notes, Halve keeps the first half, a rate change scales them (a length change that comes with a new clip rate, even exactly 2x, is a conversion), an undone overdub hides its layer and a new overdub replaces it; any other change of the audio (Fix loop region, an import, Merge) drops the MIDI. A Multitrack item keeps it in `SongItem::midi`; a bounce, a stem split or Reverse leaves it audio only.
- **Editor.** Cell menu or item menu ▸ **Edit MIDI...** (`MidiEditor`, a non-modal window). Click selects (Shift adds, drag a box), drag moves on the grid (Alt: free), drag a right edge for length, double-click adds or removes, Delete removes, arrows move a step / transpose (Shift: an octave), the lane below sets velocities, **Quantize** (Q) moves starts (and with **Lengths too**, lengths) onto 1/4 to 1/32 or triplets. Loops snap to the scene's beat from the loop start; items to the timeline's beats. Undo / Redo (Cmd/Ctrl+Z, Shift+Cmd/Ctrl+Z) step through the visit.
- **Playing an edit.** `MidiEditSession` (src/model) is the editor without its window. 120 ms after an edit a worker renders the notes offline. A Multitrack item renders with a fresh instance of the take's preset, its macros and trim, goes in with `SongModel::replaceMidi` as one Multitrack undo step, and is read-only when it was played on a plugin.
- **A loop's edit is recorded with the sound as it is now** (`MidiTakes::soundNow`, then `MidiRender::render` with a `Sound`): instrument, trim, live FX with the plugins at their insert points, pan, in the engine's order, the latency taken out so that each sound lies on its note, and what rings on past the end wrapped over the start (4 s; with effects or a plugin up to 8 s, less after 2.5 s of silence; the last 80 ms faded). Plugins play in instances of their own, loaded from the saved state on the message thread, kept for the visit and restarted before each render (`InputProcessor::restart`: silence, the first state, offline, at the scene's tempo from the first block), so the same notes give the same audio. A plugin that produced invalid audio is an error, never a recording. The notes are read-only, with the reason in the status line, while the track has no instrument in that scene, its On switch is off, or a plugin, amp model or cabinet IR is missing. A layer played on another sound does not matter: all notes play on the present instrument, and the status line says so.
- **Landing.** The render goes in with `Engine::fadeSwapClip` (state, phase and layer count kept, 10 ms crossfade, a new tag), on an overdubbed loop too: it replaces every layer, and the engine's undo of the last one goes. The swap is refused while the loop records, folds or installs an undo; after five refusals the editor stops and says why, and Close closes. A stopped audio device takes one edit when it runs again; with later ones in the editor Close first says that they are not in the loop, and closes when asked again. A change of the loop from outside (an overdub, a project undo, another device rate) reads the notes, the clip rate and the grid again. A hold on the track's button clears an edited loop, however many layers it had: there is none left to take back (`undoOrClear`).
- **Asked first.** The editor always shows that an edit records the loop again and that knob, pan and effect moves are not in the notes. A loop with a gap opens only after "Edit the notes"; the answer is for the audio as it was: a loop that changed since and has a gap makes the notes read-only until it is opened, and asked about, again. An applied edit clears the gaps.
- **Undo.** `MidiHistory` keeps the audio of every state that has sounded, the first being the loop as it was read just before the first swap (without it nothing is replaced). A step back puts that audio and its notes back exactly; no render. At most 512 MB: the oldest steps between the first and the present one lose theirs and are rendered again when they are reached. Project undo restores a loop's notes with its audio (`ProjectState::Loop::midi`). A restored, opened or pasted loop's MIDI waits for its clip to reach the slot (UI ticks may come first), as an edit's render does; notes played on that clip before the model has looked are its own (`MidiTakes::drain`).
- **Project file.** A clip or item may carry `"midi": { instrument, name, macros, trim, early?, gaps?, cyclic, length, exactLength?, notes: [[start, length, pitch, velocity, channel]], controls: [[at, b0, b1, b2]] }`. Older versions ignore the keys they do not know and play the audio, and projects without "midi" open as before.

## Third-party plugins

User VST3 (Windows, macOS) and AU (macOS) effects and instruments, hosted in src/plugins
(details: docs/FX_DESIGN.md "Third-party plugin hosting"). The engine only knows
`FxInserts` (src/engine/FxInserts.h): the input chain has one insert set and an instrument
track a live and a replay set, run at three
points of the fixed chain (pre-amp, post-cab, end); buses and outputs run theirs after
their stack. Sets are swapped like chains, the input set's latency (and an instrument track's
live set's) joins the record
compensation, and a plugin instrument is just another `Instrument` in the track's
instrument slot, played through `KeyboardHub` like the built-in ones. Scanning runs in a
child process (`--plugin-scan`); crashes and hangs are blacklisted.

## Persistence

Project = folder: `project.loopmind` (JSON) + `audio/*.wav` (32-bit float).
Settings (audio device, MIDI mappings, calibration) in the user app-data folder.

Format 2 (5.0, `"format": "LoopMind2"`): the input chain is the root key `inputFx`
(`fx`, `plugins`, `input`, `trim`); only instrument tracks save `fx` / `plugins`; clips of
audio tracks are `printedFx`. LoopMind 4.x refuses such a file ("Not a LoopMind project")
instead of loading it without its effects, and 5.0 refuses a format newer than its own.
A format 1 project is migrated on load (`ProjectMigration`): each dry loop is rendered once
through the chain it played through (scene chain, plugins and captured moves included; the
4.x frozen-replay render) and replaced in memory; the input chain starts from track 1's
sound. Nothing on disk changes until the first save, which first copies the old
`project.loopmind` and the audio it names into `backup-before-5.0/`.
Format 4 (6.6): an instrument's loops are final too. The dry ones of formats 1 to 3 are rendered
the same way at open, their notes moved onto their sound; a save over such a project keeps it in
`backup-before-6.6/` first. Details: docs/INPUT-FX.md "Format 4".

## Later (not v0)

Single-clip editor (trim, fades, gain, reverse, time-stretch), arrangement
timeline, CLAP / LV2 plugins.
