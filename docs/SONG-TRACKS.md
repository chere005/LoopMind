# Multitrack recording

Sean, 2026-12-06: "song view and loop view should both be able to record. their tracks are
completely different tracks so don't take fx from loop tracks or anything.. there needs to be
some kind of toggle between being in loop mode and song mode".

## Recording on the timeline

1. **Choose the transport target.** Open **Arrange** for Loops beside Multitrack, or use
   **Panes ▸ Multitrack** (F10). Click inside the timeline or press **F12** to switch from Loops
   to Multitrack. The top bar shows **MULTITRACK TARGET**. If you change layouts and the timeline is
   hidden, **Show Multitrack** brings it back. Pane buttons and layouts leave the target alone.
   **Space** or **P** plays and stops the song. **Home**, and the button left of Play, stop the song
   and go to the beginning of the selected items, else of the loop region when it is on, else of
   the song. Pressed again there, they go to the beginning of the song.
2. **Set up independent tracks.** The two buttons under the lanes add an audio or an instrument lane, up to 16. Each has
   its own input, colour, name, monitor, mute, solo, level, pan, output, send and 16-slot
   effects chain. Solo applies only to the timeline tracks. Playback and monitoring use
   separate instances of that chain with the same settings.
   - Click the current source for a hardware input, stereo pair or built-in instrument.
     Click the **keyboard icon** to switch to the last chosen instrument, or the
     **waveform icon** to return to the previous audio input.
     Switching between audio and an instrument keeps existing items and can be undone.
     The project stores the preset ID. Plugin instruments belong to Loops tracks.
   - Click each lane's **R** to arm it. Selecting another lane leaves those arms intact.
     A lane you add comes armed. Each input has one armed lane: arming, adding or changing
     the input of an armed lane disarms the others that share its input, including either
     channel of a stereo pair. One instrument lane is armed at a time, because the keyboard
     plays every armed instrument. An instrument and audio lanes can be armed together.
     With no arms, the selected track records. The keyboard plays the armed Multitrack
     instrument, or the selected Multitrack instrument when no instrument lane is
     armed, whatever audio lanes are. During a punch it plays the instrument lane being recorded,
     else the selected one (`Engine::songKeysMask`). **Keys** shows the receiving instruments.
     If there are none, keyboard notes follow the routing in Loops.
   - Enable **MON** to hear a selected or armed track through its effects. One track
     monitors a given input, including either channel of a stereo pair. An instrument
     can monitor alongside it. Turning MON off leaves recording enabled.
3. **Items.** `SongItem::track` indexes the timeline tracks. A loop, scene or scene stack
   copied from Loops arrives as it sounds there, at its loop level: its audio has its
   effects, and the Playback FX of its source track are **printed** into it when that track
   has some (`Engine::renderOverridePrint`). The destination track's effects
   apply on top, with every slot off by default. The `printed` flag records that the take
   carries Playback FX or is a stack member, and has no effect on rendering.
4. **Record a pass.** Set the playhead, then press the **R key** or click the transport's
   **Record Multitrack** button. With several lanes armed, the button shows their count,
   for example **Record 3 tracks**. The transport starts if stopped. Each active lane
   shows **REC** and its own red waveform. Press **R** again or **Stop Recording**
   to punch out. The sources and arm buttons stay locked until the pass finishes.
   - Each lane receives a separate audio item with the same start and duration.
     The recorder takes the signal after input trim and before the Multitrack effects.
     A built-in instrument records its stereo sound and keeps the notes: the item menu's
     **Edit MIDI...** edits them (DESIGN.md "MIDI editing"). **Undo** in Multitrack or Track
     removes the whole pass, including captured loops. Arms clear on a new project or load.
   - On **FBV Looper** in TRACKS mode, **BANK** pages A–D by four. An armed switch
     starts the group. An unarmed switch selects and records just that lane. The next
     empty switch adds a lane and records it. Press again to stop. A hold during a
     multitrack recording ends the pass and discards only that switch's take. After
     the pass, a hold takes back that lane while the recording is the latest edit.
     **FBV Pedals** keeps its effect assignments.
5. **Old projects.** Timeline items keep their track index. Multitrack creates a track
   for each index in use, with the original Loops track's name, default settings and
   all effects off. Items that used to play through a Loops track's replay effects
   now play dry. Drag the loop in again to bring its sound. If the project has no
   timeline items, use the add buttons in Multitrack to create the first track.
6. **Mixer.** In Multitrack, the mixer shows the timeline tracks alongside buses and outputs.

## Original implementation phases (LoopMind 1.10)

- **Phase 1, engine:** song track strips (params reuse `TrackParams`; chain slots for playback and
  monitor; peaks), `renderSongTrack` (items → chain → volume / pan / mute / solo → output pair, bus,
  send; the monitor through the monitor chain when this is the selected song track in Song mode
  and MON is on), LOOPER `renderTrack` no longer renders song items, the mode flag, the chunked
  recorder with punch in / out commands and latency compensation, tests (render, solo, monitor
  owner per mode, a punched take lands at the right sample, chunk starvation stops cleanly, zero
  audio-thread allocations while recording and playing).
- **Phase 2, model and UI:** `ProjectInfo` song tracks (save / load, migration above), SongModel
  track list (add, delete, rename, reorder), SONG lane headers with input, MON, M, S,
  volume, pan, FX (opens the song track's chain in the existing chain editor), selected-track
  highlight; addClip / addScene / addSceneStack print; LOOP | SONG switch, Record / space / FBV in
  Song mode; growing take; mixer strips; README; snapshot panels for both modes.

## Current engine API (`src/engine/Engine.h`, `SongRecorder.h`)

Song strips (`kMaxSongTracks = 16`, `Types.h`; `SongItem::track` and `SongSnapshot` index them):

- `SongModel::publish` uses `setNumSongTracks` to set the number of active strips. `getNumSongTracks()` returns that count.
- `TrackParams& songTrackParams (int st)`: volume, pan, mute, solo (among song tracks only), monitor, inputChannel / stereoInput / inputTrim, outputChannel / outputBus / sendBus / sendLevel, input / output meters. `liveFx`, `replayFx`, the scene flags and `instrumentOn` are unused.
- `setSongTrackChain (int st, unique_ptr<InputProcessor>)`: the MONITOR chain (a `MixerFxStack` built from the same 16-slot `FxStackConfig` a LOOPER track uses; edit it live with `updateSlot` / `setEffectBypassed`). A stack also creates the PLAYBACK instance (a `MixerFxPlayback` with its own DSP history, set from the monitor chain's snapshot every block, so both always sound the same; it keeps running 4 s after the last item for tails). `getSongTrackChain (st)`, `getSongTrackPlaybackChain (st)`, and `setSongTrackPlaybackChain (st, chain)` for an explicit playback processor (tests). No plugin inserts on song strips yet.
- `setAppMode` chooses Loop or Song. Song mode monitors the selected and armed strips that have MON on. `setSelectedSongTrack` and `setSongArmMask` are independent. Each set bit in the mask enables its zero-based track index. The engine accepts any mask. `SongModel` keeps one armed lane per input (`setArms`).
- `setSongInstrumentPreset (st, preset)` chooses a built-in instrument. A preset of −1 restores the hardware input. `songInputIsStereo (st)` covers both stereo pairs and instruments.
- `LOOPER renderTrack` no longer plays song items. Song items play from `Engine::render` via `renderSongTrack` in either mode (the song transport is independent of `appMode`).

Recording runs on the message thread except where noted.

- `startSongRecord (st)` records one strip. `startSongRecordMask (mask)` starts a group.
  An empty mask, a missing strip, an outstanding request or unavailable recording
  buffers cause the call to return false. `stopSongRecord()` ends the whole group.
- The audio thread writes all tracks into shared, preallocated chunks. A chunk holds
  ten seconds of stereo for one track, divided among simultaneous tracks in whole
  50 ms bins. `songRecordChunkSamples()` reports the resulting capacity per track.
  `serviceSongRecorder()`, called by `Engine::service()`, keeps a target of six chunks
  free and assembles completed audio on the message thread. Buffer starvation ends
  the entire group together and reports the interruption.
- Hardware inputs use input plus output latency and calibration. A built-in instrument
  uses output latency. Capture continues through the longest delay, then each lane
  is trimmed to the same span. Mono takes have one channel and stereo takes have two.
- `pollSongRecording` delivers a completed group in ascending track order. Each
  `SongRecording` reports its track, start, take and end reason. `moreTracks` is true
  until the group's final result. The first result carries shared loop spans.
  A null take means no audio was recorded.
- `songRecordStatus (st)` reports a track's request, activity, start and length on any
  thread. After servicing, `songRecordPeaks (st)` supplies one peak per 50 ms on
  the message thread. The no-argument versions use the lowest track in the group.
- The song can play past its last item while a take runs.

## Loops captured while SONG records (1.11)

Sean, 2026-12-06: "if a loop starts playing during song record, it should insert itself as a stack as a track (one track per scene)".

Always on while a song take runs; no setting.

- **Engine (audio thread).** `Engine::songCaptureScan`, once per 512-sample chunk after the strips render, from the punch-in until the take ends. A LOOPER slot (track, scene) is audible when it is Playing or Overdubbing (looper running, not stopping, clip not empty). Every change of that flag becomes a `SongLoopEvent { track, scene, start | end, song sample, loop read position }` in a preallocated SPSC FIFO (`songLoopEvents`, 1024). Launches, stops and scene switches take effect at chunk starts (process() splits blocks at every scheduled action), so the song sample (`SongPlayer::audioPosition()`, no latency compensation) is exact. Loops already playing at the punch-in count as starting there. On overflow the event is dropped and `SongRecording::loopsDropped` is set (the model shows a message). No allocation, lock or log.
- **Delivery.** `serviceSongRecorder` collects live spans in `songRecordLoops()`.
  The first result of the group carries the spans clamped to `[start, endSample)`.
  A loop still playing at punch-out ends there in the recording. A pass with no
  recorded audio can still carry loops.
- **Model.** `SongModel::serviceRecording` wraps all the group's audio items and `captureLoops` in one undo gesture. Per scene: the SONG track whose `SongTrackInfo::captureScene` is that scene (saved in the project, `captureScene`; old projects: none), else a new track named after the scene ("Scene N" when unnamed; the selected record track does not change); at kMaxSongTracks the scene is skipped with a message. Each continuous activation (the union of the scene's loop spans; a gap starts a new one) is one stack id; each span is a member: start / length = the span, `offset` = the loop read position at the start (so it lines up with what was heard), the loop printed once per take through `printLoop` (shared by its spans), gain / pan / mute from the source track as `addSceneStack`, `sourceTrack`, `sourceScene`, `printed`. The clip is read when the take is delivered, so a loop overdubbed during the take gives its final content.
- **View.** While recording, the scene's lane (once it exists) draws each loop span as an outlined box growing to the playhead. Items appear at punch-out. Snapshot: `--panel song-capture`.
