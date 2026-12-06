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
