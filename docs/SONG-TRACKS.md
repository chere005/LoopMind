# SONG tracks (LoopMind 1.10)

Sean, 2026-12-06: "song view and loop view should both be able to record. their tracks are
completely different tracks so don't take fx from loop tracks or anything.. there needs to be
some kind of toggle between being in loop mode and song mode".

## Decisions

1. **Two modes, one switch.** `AppMode { Loop, Song }`, shown as a **LOOP | SONG** switch in the top
   bar (key F12; saved in the app settings). It decides what the transport, the Record button, the
   space bar and the FBV A–D act on, and which track the live input is monitored through.
   - Loop: everything as today.
   - Song: Play / Stop / space run the song transport. Record (button, R) punches in on the
     selected song track at the playhead (the song starts playing if stopped) and punches out on
     the next press. FBV A–D (LOOPER board mode, TRACKS): song tracks 1–4 of the page: press =
     select it and punch in, press again = punch out; hold = undo that track's last take. BANK pages
     by four like TRACKS. PEDALBOARD mode is unchanged in both modes.
   - Monitoring: in Loop mode the live LOOPER track's chain monitors the input (as today); in Song
     mode the selected song track's chain does (its input, its MON switch).
2. **SONG tracks are their own tracks.** Up to 16 (`kMaxSongTracks`), independent of LOOPER tracks:
   name, colour, input (channel / stereo pair), MON, arm-free (the selected track records), mute,
   solo (solo among song tracks), volume, pan, output pair / bus and send like a LOOPER track, and
   their own fixed track chain (the same 16-slot `FxStackConfig` LOOPER tracks use, its own
   settings and presets). No scene effects, no replay-versus-live split: the song track records
   dry and plays its items through its chain; the monitor runs a second instance of the same
   settings. Nothing is shared with LOOPER tracks.
3. **Items.** `SongItem::track` indexes SONG tracks. Anything brought from the LOOPER (a loop, a
   scene, a scene stack) arrives **printed**: rendered through its LOOPER track's replay effects
   at its loop level (`Engine::renderReplayPrint`, as scene stacks do today; dry with a message if
   the track has plugin inserts), so it sounds as it did in the LOOPER; the song track's own chain
   then applies on top (it starts with every slot off). The `printed` flag no longer changes the
   render path; it only records that the take carries effects.
4. **Recording (RT-safe, unbounded).** A pool of preallocated chunks (10 s stereo at the device
   rate each). The message thread keeps a free-chunk SPSC queue topped up (at least 6 free while a
   track records); the audio thread takes chunks, writes the dry input (input trim applied, the
   same input latency compensation LOOPER recording uses) and hands full chunks back through a
   second SPSC queue with their peaks; it never allocates or frees. If the free queue runs dry the
   take stops with a message (never a glitch). Punch-out: the message thread joins the chunks into
   a `SongTake`, trims it to the punched span, and adds the item at the punch-in position on that
   track: one undo step. While recording the SONG view draws the growing take (red) from the
   chunk peaks.
5. **Old projects.** Song items keep their track index; a SONG track is created for each index
   used, named after the LOOPER track it used to sit on, default settings, every chain slot off.
   Items that used to play through a LOOPER track's replay effects now play dry (release notes
   say so; drag the loop in again to bring its sound). Projects with no song load with no SONG
   tracks; the SONG view offers **+ Track**.
6. **Mixer.** In Song mode the mixer shows SONG track strips instead of LOOPER track strips
   (buses and outputs as today). (Phase 2.)

## Phases (Sonnet agents, reviewed by the Mac session between phases)

- **Phase 1, engine:** song track strips (params reuse `TrackParams`; chain slots for playback and
  monitor; peaks), `renderSongTrack` (items → chain → volume / pan / mute / solo → output pair, bus,
  send; the monitor through the monitor chain when this is the selected song track in Song mode
  and MON is on), LOOPER `renderTrack` no longer renders song items, the mode flag, the chunked
  recorder with punch in / out commands and latency compensation, tests (render, solo, monitor
  owner per mode, a punched take lands at the right sample, chunk starvation stops cleanly, zero
  audio-thread allocations while recording and playing).
- **Phase 2, model and UI:** `ProjectInfo` song tracks (save / load, migration above), SongModel
  track list (+ Track, delete, rename, reorder later), SONG lane headers with input, MON, M, S,
  volume, pan, FX (opens the song track's chain in the existing chain editor), selected-track
  highlight; addClip / addScene / addSceneStack print; LOOP | SONG switch, Record / space / FBV in
  Song mode; growing take; mixer strips; README; snapshot panels for both modes.

## Phase 1 API (engine, `src/engine/Engine.h`, `SongRecorder.h`)

Song strips (`kMaxSongTracks = 16`, `Types.h`; `SongItem::track` and `SongSnapshot` index them):

- `setNumSongTracks (int)` / `getNumSongTracks()`: how many strips run (items on a strip that does not run are silent). `SongModel::publish` grows it to cover the items' tracks until Phase 2 owns the list.
- `TrackParams& songTrackParams (int st)`: volume, pan, mute, solo (among song tracks only), monitor, inputChannel / stereoInput / inputTrim, outputChannel / outputBus / sendBus / sendLevel, input / output meters. `liveFx`, `replayFx`, the scene flags and `instrumentOn` are unused.
- `setSongTrackChain (int st, unique_ptr<InputProcessor>)`: the MONITOR chain (a `MixerFxStack` built from the same 16-slot `FxStackConfig` a LOOPER track uses; edit it live with `updateSlot` / `setEffectBypassed`). A stack also creates the PLAYBACK instance (a `MixerFxPlayback` with its own DSP history, set from the monitor chain's snapshot every block, so both always sound the same; it keeps running 4 s after the last item for tails). `getSongTrackChain (st)`, `getSongTrackPlaybackChain (st)`, and `setSongTrackPlaybackChain (st, chain)` for an explicit playback processor (tests). No plugin inserts on song strips yet.
- `enum class AppMode { Loop, Song }`; `setAppMode / appMode()`; `setSelectedSongTrack / selectedSongTrack()`. Loop: the live LOOPER track monitors, song strips never do. Song: only the selected strip monitors (its MON on), the LOOPER live monitor is off. The volume pedal still swells the LOOPER live track only.
- `LOOPER renderTrack` no longer plays song items. Song items play from `Engine::render` via `renderSongTrack` in either mode (the song transport is independent of `appMode`).

Recording (message thread unless noted):

- `bool startSongRecord (int st)`: punch in at the song position (the song transport starts if stopped); false if a take is already requested or `st` is not a running strip. `void stopSongRecord()`: punch out.
- Latency: input arriving at song position P is placed at P minus (input + output latency + calibration), as LOOPER recording does; capture continues that long after the punch-out. A take is dry, with the strip's input trim applied; mono input gives a 1-channel `SongTake`, stereo gives 2.
- `serviceSongRecorder()` (also called by `Engine::service()`): tops up free chunks (10 s each, 6 kept free, allocated on first use), appends filled chunks to the growing take, delivers finished takes.
- `bool pollSongRecording (SongRecording&)`: `{ songTrack, start, take, end }` oldest first. `take` is null when nothing was recorded; `end` is `Punched`, `TransportStopped`, `Located` (the playhead jumped), `Starved` (free chunks ran out: the take stops cleanly at what it has) or `Cancelled`. The Phase 2 model adds the item at `start` on `songTrack` (one undo step).
- `SongRecordStatus songRecordStatus()` (any thread: active, requested, songTrack, start, length so far); `songRecordPeaks()` + `songRecordPeakBinSamples()` (one peak per 50 ms of the running take, for drawing it growing red); `songRecordChunkSamples()`.
- The song plays on past its last item while a take runs; it stops at its end after the punch-out.
- Not done in Phase 1: record-arm UI, FBV routing, saving song tracks, undo of a take (all Phase 2).

## Loops captured while SONG records (1.11)

Sean, 2026-12-06: "if a loop starts playing during song record, it should insert itself as a stack as a track (one track per scene)".

Always on while a song take runs; no setting.

- **Engine (audio thread).** `Engine::songCaptureScan`, once per 512-sample chunk after the strips render, from the punch-in until the take ends. A LOOPER slot (track, scene) is audible when it is Playing or Overdubbing (looper running, not stopping, clip not empty). Every change of that flag becomes a `SongLoopEvent { track, scene, start | end, song sample, loop read position }` in a preallocated SPSC FIFO (`songLoopEvents`, 1024). Launches, stops and scene switches take effect at chunk starts (process() splits blocks at every scheduled action), so the song sample (`SongPlayer::audioPosition()`, no latency compensation) is exact. Loops already playing at the punch-in count as starting there. On overflow the event is dropped and `SongRecording::loopsDropped` is set (the model shows a message). No allocation, lock or log.
- **Delivery.** `serviceSongRecorder` drains the events into spans (`songRecordLoops()`, live); the `Ended` message carries the take's end sample (`start + length`) and `pollSongRecording` returns `SongRecording::loops`: every span clamped to `[start, endSample)`, open spans closed at the end. A take that recorded nothing still carries its loops.
- **Model.** `SongModel::serviceRecording` wraps the audio item and `captureLoops` in one undo gesture. Per scene: the SONG track whose `SongTrackInfo::captureScene` is that scene (saved in the project, `captureScene`; old projects: none), else a new track named after the scene ("Scene N" when unnamed; the selected record track does not change); at kMaxSongTracks the scene is skipped with a message. Each continuous activation (the union of the scene's loop spans; a gap starts a new one) is one stack id; each span is a member: start / length = the span, `offset` = the loop read position at the start (so it lines up with what was heard), the loop printed once per take through `printLoop` (shared by its spans), gain / pan / mute from the source track as `addSceneStack`, `sourceTrack`, `sourceScene`, `printed`. The clip is read when the take is delivered, so a loop overdubbed during the take gives its final content.
- **View.** While recording, the scene's lane (once it exists) draws each loop span as an outlined box growing to the playhead. Items appear at punch-out. Snapshot: `--panel song-capture`.
