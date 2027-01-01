# LoopMind 5.0: one input chain, loops record wet

Sean, 2026-12-14: in the LOOPER, effects are no longer per track. One pedalboard chain sits on
the live input, before the looper, and loops record wet, like a hardware pedalboard into a
hardware looper. The Multitrack keeps per-track FX. Instrument tracks keep their own FX.

## The model

```
 board input (In 1) -> trim -> VOL pedal -> INPUT CHAIN (16 slots + user plugins) -+-> monitor (the track holding MON)
                                                                                   +-> record / overdub (every track on that input)
 other input (In 2) -> track trim ------------------------------------------------+-> monitor, record (dry)
 instrument --------> track trim -> its own FX, plugins and pan -----------------+-> monitor, record / overdub
```

- **The input chain** (`Engine::setInputChain` / `setInputInserts`, `ProjectInfo::inputFx`,
  `MixerStripKind::Input`) is one `MixerFxStack` (the fixed track chain) with one live set of
  user plugin inserts. It owns the preset, the board's effect switches, TAP, the pedal (VOL
  before the chain, WAH / WHAMMY / GAIN / DLY TIME inside it), the wah latch and the tuner tap.
  Every board action in the engine goes through `boardStack()` / `boardInserts()`; no action
  names a track. `Engine::liveInputTrack`, `TransportStatus::liveTrack` / `liveInput` are gone.
- **The board input** (`Engine::setBoardInput`, saved with the project) is the device input the
  chain is on: a channel, or a stereo pair. An audio track records the chain's output when its
  input is exactly the board input; a track on any other input records and monitors that input
  dry (a microphone beside the guitar). It is not derived from the selection, so selecting a
  track, Add audio track, FUNCTION 1 and an empty switch never move it. It changes in these ways only:
  the input menu of the mixer's Input FX strip (`Engine::moveBoardInput`: the tracks that record
  it come along, their MON unchanged); a track's input menu when that track was the last one
  on the board input (the board follows its only track); the device opening for a fresh project
  (its tracks with no clips follow the remembered input, and the board with them, while the
  board input is usable). A board input the device lacks or has disabled, at open or at a
  device change, moves nothing, not even a fresh project's empty tracks: the
  board and every track keep their inputs, in the engine and in the file, and the open or
  device message (`ProjectIO::boardInputNote`, repeated in the sample rate message when the
  same device change converted the clips) names the missing input and says to plug the
  interface back in or pick another input in the Input FX menu. Until then the chain, and every
  track on its input (an added one too), hears nothing; when the interface is back everything
  works as it was, with nothing to move back. Every move goes through `Engine::retargetBoardInput`: the
  instrument tracks that were on it come along, so "Back to an audio input" returns to the
  chain.
- **New tracks are on the board input.** Add audio track, FUNCTION 1, an empty track switch
  (`Engine::addTrack`, `cycleTrack`: in the engine, before an empty switch's take starts) and
  a new keys track put the track on the board input, whatever input it was left on while
  unused, so a new track always records the input chain, from its first sample (its input
  source starts fresh, nothing of an input it read before fades out into an empty switch's
  take). A removed track, an opened project's unused tracks and the unused tracks after a
  device change go back to it too. The remembered input (`AppSettings::lastTrackInput`) is the
  board input as it is after a pick in any input menu: a pick that moved the board changes
  it, a microphone picked on a second track does not. It is the board input of a fresh project
  only (app open, New project, the device opening late); a track on another input is chosen in
  its own menu.
- **Input trim** of the board input is one value (`Engine::setBoardTrim`), before the chain: it
  sets how hard the guitar hits the amp. The mixer's trim knob of every track on the board
  input shows and edits it. Tracks on other inputs keep their own trim.
- **Audio tracks have no FX unless VOX is on** (next point). No live chain, no plugin inserts, no scene chains. A take
  from an audio input plays back as recorded. A take from
  the board input is stereo when the board has a chain or plugins (a mono guitar leaves a
  stereo chorus or reverb in stereo); with neither it has the input's own channels.
- **Vocal FX (VOX)** is the one exception, switched per track by hand (`TrackParams::vocalFx`,
  `ProjectInfo::vocalFx`). Such a track leaves the board input's chain whatever its input is: it
  has its own input with its own trim and its own chain (`vocalChain()`, nine fixed slots), and that
  is what its MON plays and its takes and overdubs record, in stereo. An instrument track has none;
  the setting waits for it to be an audio track again. Switching fades, without a click. The chain
  and the switch are saved per track (`"vocalFx": { on, fx }`) and are not part of a scene, a board
  preset or the plugins. MIDI keys play the chain's Vocoder while that track is selected, before any
  instrument (`Engine::playVocoder`), and a keyboard's macro knobs turn it (`KeyboardHost::effectTrack`,
  `VocoderKnob`); `ProjectInfo::takeLiveVocals` brings those moves into the project. Keys offers the styles of
  `VocalStyles::keyed()` beside the instruments (`InstrumentTracks::chooseVocoder`). `"style"` names the one
  a reset returns to. A Multitrack lane has no switch: a vocal style is its chain.
- **Instrument tracks** (a track can be one in one scene and an audio track in another,
  docs/DESIGN.md "Model"; what follows is per scene): the instrument renders into the track and
  runs through the track's own chain (EQ, delay, reverb...), its plugins and its performance pan
  (`TrackParams::playPan`). That is what the monitor plays and what a take, an overdub and a
  ring-out over the loop start record, with MON on or off, so an instrument's take is final like
  an audio one. With **Live FX** off both are dry. A loop is therefore finished audio on every
  track, wherever it comes from (a take, an open, an import, a paste, undo): it plays as it is, and
  moving or copying it never changes it. The loops an older version recorded dry are rendered when
  the project is opened ("Format 4" below). The one thing that acts on a finished loop is its
  track's **Playback FX**, a stack the player sets (`Engine::setPlaybackFx`): it is not written into the
  loop, only into what is made of it (a merge, a loop stack, a Multitrack item:
  `Engine::renderOverridePrint`). The FX belong to the instrument slot:
  emptying the slot ("None") clears them. When the instrument is taken out, its chain and plugins
  run on only while they fade out (5 ms), so an audio track is never coloured by a leftover
  chain.
- **MON, arm, input, mixer** are unchanged: one monitoring track per input
  (`setTrackMonitor`, `enforceMonitorRule`, `monitorSuccessor`), faders, mute, solo, sends. The
  chain's output is heard through the strip of the track that holds the board input's MON.
  What stays of the old hand-overs is about the input only: a track that becomes an instrument
  track remembers the MON it had as an audio track (`ProjectInfo::audioMonitorBeforeInstrument`,
  saved as the track's `audioMonitor`), so "Back to an audio input" never switches on a MON
  the player had off; a track that becomes an instrument without the player choosing it (a scene
  launch, a keyboard's press, an undone pedal take) hands the MON on until it is an audio track
  again (DESIGN.md, "MON follows the kind"); and a project that starts here (new, reset) has its first track heard
  (`BoardController::loadStartupSound`).
- **Multitrack** is unchanged: every lane has its chain, monitor and playback instances. A
  loop moved to the Multitrack carries its audio as it is, printed through its Playback FX when it
  has some.

## What was removed

`liveInputTrack` and its instrument-track judgment word; `BoardController::inherit`,
`giveBoardSound`, `isFresh`, `lastLive`, the per-track `sounds` memory, `lastTrackRemoved`'s
sound clean-up; `ProjectInfo::audioFxBeforeInstrument`, `wantsAudioSound`, `sceneTrackFx`;
`Engine::setSceneTrackChain` and the scene chain slots; the MON hand-over stored with a
stashed sound (the MON itself is kept, see above); the mixer's Shared / This Scene / Relink
scope and the scene picker.

In 6.6, with every loop finished audio: the replay rack that played an instrument's dry loops through
its FX, its frozen renders, `ClipBuffer::printedFx`, the recorded effect changes, the second instance
of an instrument track's plugins, and the switches Replay FX, Capture FX changes and Replay captured
moves. Their keys in older projects are read for the conversion only.

## Per-scene sound

Dropped. A scene's own chain existed so that loops of different scenes could play through
different effects while sharing a track. Loops now carry their sound, so the playback reason
is gone. What would remain is "launching a scene recalls a preset on the live input". That is
a new behaviour, not a migration of the old one: it would change the sound under the player's
hands at a scene's quantised launch point, including while a take is running, and it would
need its own rule for scenes launched by the engine (follow, loop end). The board already
recalls presets by foot (hold STOMP / MOD / DELAY / REVERB, in both modes). Not clean enough to
keep: scenes hold loops only.

## Latency and PDC

Recording writes input arriving at transport position `p` to clip index
`p - recLatency - anchor`. Before 5.0, `recLatency` was device input + output + calibration,
plus the latency of the plugins the track replayed its loops through, because the dry take had to
come out of them on the grid. Now the delay is in the signal being recorded, and the same sum compensates it:

```
 recLatency (track on the board input) = device in + out + calibrationMs
                                        + input chain latency (the Amp's oversampler)
                                        + input plugin latency
 recLatency (track on another input)   = device in + out + calibrationMs
 recLatency (instrument track)         = keyboard buffer + device out + instrument latency
                                        + its live chain and plugin latency (Live FX on)
```

So a note played on the beat lands on the beat in the clip whatever the chain's latency, and
`calibrationMs` keeps its meaning (the round trip the device does not report). The chain's
latency is read when the take or the overdub starts and held for it (`Slot::recLatency`,
`dubLatency`), exactly as the device latency already was. It is the delay the signal really
has (`InputProcessor::signalLatencySamples`): the Amp's oversampler only while the Amp is on,
because a slot that is off passes the signal undelayed (a chain with every slot off records
sample for sample what came in). Plugin inserts keep their latency when bypassed, so theirs
always counts. The capture window stays open for
`recLatency` after the close press, so the chain's tail of the last note is in the clip.
The Whammy's shifted path keeps its uncompensated nominal delay, as before.

The monitor is delayed by the chain's latency and nothing can compensate that; it was already so.

## Real time

The chain runs once per chunk in `Engine::renderBoardInput`, before the tracks, into a fixed
scratch buffer the tracks read. It runs while a track on the board input exists, so the
amp's leveller and the tails are already settled when a take starts. In Multitrack mode it
runs only while such a track captures, or while its monitor still fades out after the switch
to Multitrack, so the monitored sound fades instead of being cut. Swaps use the existing chain slots (prepared on the
message thread, exchanged atomically, retired after two blocks). No allocation, no lock.

## Project format 2 and migration

`"format": "LoopMind2"`, `"version": 2`. An older LoopMind checks the format string only, so
it refuses the project ("Not a LoopMind project") before it resets anything, instead of
loading it and dropping the input chain. From 5.0 on a newer format is refused with "saved by
a newer LoopMind".

New keys: `inputFx { fx, plugins, input { channel, stereo }, trim }`, clip `printedFx` (until
format 4), an instrument track's `audioMonitor`.
Gone: track `sceneFx`, `audioFxBeforeInstrument`, and `fx` / `plugins` / `liveFx` /
`replayFx` / `captureFxChanges` / `replayFxChanges` of audio tracks.

Opening a version 1 project (`ProjectMigration`):

1. **The input chain** starts from the sound of one track (`ProjectMigration::inputSource`):
   track 1 when it is an audio track (the live track of a freshly opened 4.x project), else
   the lowest audio track that monitors, else the lowest audio track. It takes that track's
   scene 1 chain if the scene had its own, else its track chain, with its plugins and trim,
   and the board input becomes that track's input (when it names a valid one). A project with
   no audio track gets the saved default sound, else Clean, like a new project.
2. **Every loop on an audio track** that was not already printed is rendered once, offline,
   through the chain it played through: the scene's own chain where the scene had one, else
   the track's; its recorded FX moves when the track replayed them; its layer gain; its
   plugins (fresh instances from the saved state, never the engine's). It is the render
   4.x froze a replayed loop with (`Engine::renderPrint`, the DSP of `MixerFxPlayback`): 12 s of loop passes so tails
   wrap the seam, then one pass kept. The result replaces the clip in memory, stereo. A track
   with Replay FX off was heard dry: its loops are final as they are.
3. **Instrument tracks** keep their chain and plugins; their loops are rendered like the others,
   a scene that had its own chain through that one.
4. NAM models and cabinet IRs are loaded by the render rack itself (`MixerFxPlayback::prepare`:
   `NamLibrary::scan`, `CabIrLibrary::prepareRate`; both libraries lock, so the worker threads
   may). A NAM file, user IR or plugin that is missing on this computer is reported in the open
   message (`ProjectInfo::fxNotes`, once per track); the loop is rendered as 4.x would have
   played it here (without the model or IR, the plugin passed through). The dry recording is in
   the backup, so nothing is lost.
5. Nothing on disk changes at open. The first **save into the same folder** copies the version 1
   `project.loopmind` and every audio file it used into `backup-before-5.0/` (a complete 4.x
   project, openable in LoopMind 4; `-2`, `-3`... when a folder of that name is already
   there), then writes the new project. A failed backup fails
   the save and leaves the old project as it was. Save As to another folder leaves the
   original untouched.

## Format 4

`"version": 4` (LoopMind 6.6): every loop is finished audio, an instrument's too. Version 3 (6.0
to 6.5) and version 2 (5.x) saved the loops of instrument tracks dry; an older LoopMind would
record dry layers into a version 4 project and drop its performance pan, so it refuses it. A clip no
longer saves `printedFx` or `fxChanges`, a track no longer `replayFx`, `captureFxChanges` or
`replayFxChanges`.

Opening a version 1, 2 or 3 project gives each loop one fate (`ProjectMigration::fateOf`), with what
its cell played through in its own scene (`sameAs` resolved):

1. An entry with `convert` (a loop an earlier open could not read or render) goes first: it is
   rendered with the chain, plugins and tempo saved in it, whatever its cell is by now.
2. Already printed, on an audio track, Replay FX off, a Playback FX stack on (it played instead of
   the replay rack), or a chain that is off with no recorded changes and no plugins: final as it is.
3. Everything else is rendered once, as above, at the tempo its scene played at: in Free mode the one
   its own length and saved tempo give (`TempoGrid::freeTempo`, as the engine finds it at a launch;
   a scene never launched has no tempo saved), in Tempo mode the project's.

- **Notes.** A converted loop keeps its MIDI. Before version 4 a take's notes were saved ahead of its
  sound by the latency of its plugin instrument, and of the effects and plugins it was played
  through. `ProjectMigration::alignNotes` moves them later by the latency of what the loop was
  rendered through, and by the instrument's when the take was played on the plugin the cell has. If
  that plugin is missing, the take's MIDI is saved with `"early": true` and moved by the open that finds it.
- **A window** (`ProjectMigration::openMessage`) names what must not pass unseen: loops that could not
  be converted, loop stacks that lost their layers, missing pieces. The rest is in the open message.
- **A loop stack** that has to be rendered becomes one loop; its layers stay in the original project,
  which is not saved over (`ProjectInfo::saveAsCopy`).
- **A plugin that breaks down while a loop is rendered** counts as missing for the whole loop: it is
  rendered again without that plugin from the start, and the window names it. When it cannot be told
  which one it was, the loop is not converted and stays in the project.
- **Live FX off, Replay FX on**: the message says that new takes there are recorded without effects.
- **A missing plugin, NAM model or cabinet IR**: the loop is rendered without it, as the older version
  would have played it here, and the window names it and the loops (`ProjectInfo::convertedWithout`).
  A plugin, amp or cabinet that was switched off is not missed.
  The original project is the way back.
- **A loop that cannot be read or rendered** stays in the project with `convert`; its recording is kept
  on disk after it is rendered from a version 4 project, which has no backup; rendered there without a
  missing piece, that project is saved as a copy too.
- **A loop that was not loaded is always saved again**, whatever became of its cell. With its cell free
  it is an entry of `clips`. When another loop is there by now, or its track or scene is gone, it is in
  the root's `waitingClips` (the same entry; a reader that does not know the list ignores it). An open
  gives a waiting loop its own cell if that is free, else the next free cell of its track, and names it
  in the window. Without a free cell it goes on waiting, and the window says so. Its `sampleRate` is the
  rate its lengths are at, since the project may be saved at another one meanwhile. Only deleting its
  track lets go of it; the question before that counts it.
- **Nothing on disk changes at open.** The app saves an older project as a copy in a new folder
  (`ProjectInfo::saveAsCopy`). A save into the same folder first copies the whole project into
  `backup-before-6.6/` (version 1: `backup-before-5.0/`); a failed backup fails the save.

Settings need no migration: presets and the default sound are a chain, plugins and the switch
table as before and are now applied to the input chain; the FBV / FCB mapping profile stays
`loopmind-9` and every action and continuous id keeps its name (`UndoLive`, `LiveTrackFader`
and `LivePedal` keep their saved ids).

## Tests

`InputFxHook` (engine: wet takes, PDC through the chain, loops unchanged by the chain,
instrument tracks), `InputChain` (board and track routes: nothing moves a sound, MON rules),
`ProjectMigration` and `PluginMigration` (version 1 projects, the backup, refusal of a newer
format), `ProjectFormat4` (a project 6.4 saved against what 6.4 played, notes, backups, missing pieces), `PluginLatency` / `PluginNoAllocation` (plugins on the input chain), the
`WindowsAddTrackRoutes` self-check in the app.
