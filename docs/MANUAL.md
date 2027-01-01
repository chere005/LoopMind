# LoopMind manual

How to use the app. Building and the source layout are in the [README](../README.md).

## Your first loop

1. Optional: click **Start Click** for a click track (on the board, just start with A: see [Using the board](#using-the-board-fbv-shortboard-mkii)).
2. Click an empty cell or **Record Loop** for the selected cell. On the FBV, press **A** for the first track; **B**, **C** or **D** record on tracks 2–4 (and add them if the project has fewer). LoopMind opens (and **New** starts) in Free mode: the first loop of a scene is as long as you play it and sets that scene's loop length and tempo.
3. Click **Finish Loop** or press the same FBV switch again. The loop closes and starts playing. Later loops in the same scene start the moment you press and stay in time with it (see [Loop lengths](#loop-lengths-per-scene)).

Use the arrow below **4/4** for recording presets. The Tempo presets (**4/4 Straight**, **4/4 with One-Bar Count-In**, 3/4, 6/8, 7/8) record whole bars at the set tempo and bring back the **Quantize** and **Count-in** menus. **Free Loop** returns to the per-scene loops.

### Loop lengths, per scene

In Free mode every scene keeps its own loop length L. The top bar shows it when there is room ("Loop 4.25 s · 113 BPM", or "free — first loop sets length" for an empty scene), and so does each scene header.

- The first loop in an empty scene is free length. It sets L and the scene's BPM (a bar count that lands between about 70 and 160 BPM). The click follows the scene that is playing.
- Any later take in that scene starts immediately and is phase-locked: what you play at loop position p is stored at p (the part of the first pass before your press stays silent).
- Its length is a whole number of loops, k × L, where k is how long you recorded (start press to close press) in loops, rounded to the nearest: under 1.5 L gives 1 loop, 1.5 L up to 2.5 L gives 2, and so on.
- If you close before that end, it keeps recording to it. If you close a little past it, the clip ends right away and what you played past the end wraps to the loop's start: it completes a phrase you started late (filling the silent start, crossfaded in), and where the start already has your playing it is crossfaded out at the loop point instead of doubling up.
- **Only one scene plays at a time.** Launching a scene or a single clip stops every track in the previous scene when playback switches. The loops stay saved. Selecting an empty scene lets the current one keep playing until you arm a track. Arming stops the old scene right away, even if recording waits for a beat or bar. Tracks in the same scene can still play together.
- Projects saved before this give each scene with clips the length of its shortest clip.
- Right-click a scene header and choose **Duplicate scene** to copy its loops and their names into the next empty scene, named like the scene plus "2" (one is added when none is left).
- **Clear scene...** (same menu) clears every loop in the scene after a confirmation.
- **Merge scene to one loop...** (same menu, a scene with two or more loops) mixes the whole scene down to one loop after a confirmation. The loop sounds as the scene did: each track's loop at its level and pan, muted tracks (and tracks a solo silences) left out, each with its effects (they are in its audio) and through its track's **Loop playback FX** when it has some, summed. It goes onto the first track that has a loop in the scene, replacing that loop, and the other tracks' loops are removed. It is not undoable; use the duplicate below to keep the original.
- **Duplicate scene as one loop** (same menu) does the same mix into the next empty scene (one is added when there is none), named like the scene plus "merged", and leaves the original scene as it is.
- The merged loop follows the scene's own length rules: it is as long as the scene's longest loop, and shorter loops repeat inside it on their own period, so it plays exactly like the scene did (in Free mode the new scene keeps the original's loop length and tempo; in Tempo mode the bar grid applies as ever). The level and pan of the track it lands on still apply (the mix is made against them), and so do that track's own Loop playback FX. The rendering runs off the audio thread, and the loop returns to the grid when it is done. Not mixed in: group-bus, output-pair and send routing (the merged loop uses its track's routing), and live effects.
- **Scene switch** (the dropdown next to **+ Scene**, the scene menu, or Settings): **At the end of the loop** (default) lets the playing scene finish its loop before the launched one takes over; **Immediately** switches on the press. The choice is saved.

## Audio setup

1. In **Audio Settings**, use the named interface button when input and output are
   split, or **Use low-latency audio**. This pairs the interface and enables all
   supported inputs. Select a driver manually when needed, such as ASIO on Windows.
   The panel shows the driver-reported round trip and the recording shift.
2. **Monitoring**: software monitoring is **on** by default, so your guitar (Hi-Z
   instrument input) is heard through the track's input FX chain. Turn **Direct Monitor
   off in Focusrite Control**, otherwise you hear the dry signal as well.
   **One track monitors each input.** Turning **MON** on for a track (header or mixer)
   turns it off on every other track that records the same input (the same channel and
   the same mono / stereo pair); a track on another input, or an instrument track (it has
   no audio input), keeps its MON on and is heard alongside the guitar. Selecting a track
   moves the monitor to it from the track that held its input, so you hear what you play
   through the selected track's live effects. A track moved to an input nobody monitors
   starts monitoring it. A project saved with several monitoring tracks on one input opens
   with one kept: the first (the selected track is the first on load). The same rule applies
   to MON switches in Multitrack. The IN slider and the keyboard's IN knob set how loud
   the monitored input is; they are not a track's MON.
   A monitored **instrument** follows its track's fader and pan (up to +12 dB): the guitar
   keeps the IN slider as its level. Each built-in instrument carries a level trim so that
   a velocity-100 chord is about as loud as the monitored guitar at its default settings.
3. Pick a mono input or stereo pair in the track header or Mixer. New tracks (**Add audio track**,
   the board's B-D, a new keys track) start on the Input FX input, so they record the
   Input FX. LoopMind remembers the Input FX input (across restarts): the project LoopMind
   opens with, and a New project, start their Input FX on it. Moving the Input FX (its
   input menu, or the input of its only track) changes what is remembered; a microphone
   picked on another track does not. A duplicate keeps its source's input. If the
   remembered input is missing or disabled on the current interface, the Input FX input
   is used, then the first enabled input; never a disabled one. When the Input FX input of
   a project is missing or disabled (at open, or when the interface changes), nothing
   moves: the status line names the input and says to plug the interface back in or pick
   another input in the Input FX menu. Until then the Input FX and its tracks (new ones
   too) hear nothing; when the interface is back they work as before. When the
   interface opens after LoopMind (or changes), the opening project's unused tracks stay
   on the Input FX input. The Mixer shows the input device and opens Audio Settings from
   **Audio Inputs**.
4. Every change in Audio Settings (driver, device, sample rate, buffer, enabled
   inputs and outputs) is saved a moment after you make it, including changes made in
   the driver's own control panel, and the next start opens exactly that setup. What
   actually opened at start is saved too (a driver that runs 44.1 kHz when 48 kHz was
   asked for stays at 44.1 kHz on the next start).
5. **A lost interface reconnects.** When the chosen interface drops off (USB unplugged, a
   driver reset that fails, a driver that stops delivering audio), the status bar says
   "Audio interface lost" and LoopMind reopens that interface, and only it, with the same
   driver, sample rate, buffer and channels it ran with, as soon as it is back ("Audio
   interface back"). Meanwhile the computer's own device may play as a fallback; it does not become your
   choice unless you pick it, or change its sample rate, buffer or low-latency profile, in Audio Settings. An interface missing at app start connects when it is plugged in. Nothing is
   reopened while Audio Settings is open, a device you pick there wins, and if your pick
   fails to open the one you left stays closed. While it is away, an ASIO unit is retried
   every 2 s for a minute, then every 15 s; when its Windows endpoints vanished with it,
   their return reconnects at once and blind retries come every 5 minutes; a driver whose
   open stalls (an absent ASIO unit can hold LoopMind for seconds) waits 30 times as long
   as the open took. An interface that opens but delivers no audio is not back yet and is
   retried the same way. With separate input and output devices, the message names the one
   that is gone. If a fallback runs at another sample rate, the clips are converted to it at
   once, and converted back when the interface returns. That loses the clips' undo layer and
   the undo history;
   a loop copied before it has to be copied again. If that device opens but delivers no audio,
   the clips stay at their old rate until audio runs: save and import work, recording waits;
   the project on disk is unchanged until you save. With two interfaces of the same model,
   plugging in or removing one can rename the other: pick yours again in Audio Settings.
6. **Calibration offset**: if overdubs land slightly early or late against what you
   heard, nudge the calibration (ms) in Settings. Positive shifts recordings earlier.

The low-latency profile tries a 16-frame buffer when the driver offers it, with
32 and 64 as fallbacks. A session with recorded clips keeps its sample rate. Raise
the buffer if live monitoring crackles.

## Layouts and panes

Choose a layout from the **Layout** dropdown below the transport. The first launch
opens **Tiles**. LoopMind remembers the layout, including the active Focus view.

| Layout | What stays visible | When to use it |
|---|---|---|
| **Tiles** | Loops and Multitrack above Pedalboard and Keys; in a very wide window those two are a column on the right | Record loops, arrange them and play instruments together |
| **Perform** | Full-width Loops, the optional board strip and a rack with live knobs and whole-effect pages | Record and launch loops from the floor |
| **Arrange** | Loops on the left, Multitrack on the right | Drag a loop or scene onto the timeline |
| **Studio** | Loops on the left, Pedalboard above Keys on the right | Switch effects and sounds while watching the grid |
| **Focus** | One view fills the workspace under the transport | Work on a single view and switch directly to another |

In **Arrange**, select a track in Multitrack and a recorded loop, then click **Add to Multitrack**
to copy the loop to that track at the playhead, using the current **Snap** setting.
Select one item on the timeline and click **Edit clip**, or double-click it, to open
the **Track** pane. In columns, Track opens beside Multitrack and gets a full column of its own.

In **Focus**, pick **Loops** (the grid), **Multitrack** (the timeline), **Track**,
**Pedalboard** or **Keys**. You can switch to any of them, even if it was closed. The board
strip and dividers stay hidden until you choose **Restore layout** or another layout.
**Restore layout** brings back your previous panes, divider positions and board strip.
The **Focus** button above a split pane takes you straight to that view.

In the other layouts, **Panes** turns individual views on and off. At least one stays
open. New splits share the width evenly where space allows. Stacked tools share
one column. Drag a divider to resize the panes. Tiles, Arrange and Studio each
remember their own splits. **Reset split** restores the current layout's defaults. Use the menu at
the right end of the row or **F5** to arrange panes in columns, side by side or stacked.

Changing layout keeps the current transport target and footswitch assignments.
If the target is hidden, **Show Multitrack** or **Show Loops** brings it back.

## Using the board (FBV Shortboard MkII)

There is nothing to set up in LoopMind: no wizard.

**Once, in Line 6 FBV Control:** load the **LoopMind** preset (`LoopMind.fbv`) into
the board. Every switch then sends its own MIDI CC on channel 1, USB port 1,
momentary (127 on press, 0 on release). The exact settings are in
[tools/fbv/LoopMind-profile.md](../tools/fbv/LoopMind-profile.md). LoopMind has this map
built in (`src/midi/FbvLoopMindProfile.h`):

| Control | CC | | Control | CC |
|---|---|---|---|---|
| FUNCTION 1 | 20 | | A | 28 |
| FUNCTION 2 | 21 | | B | 29 |
| BANK UP | 22 | | C | 30 |
| BANK DOWN | 23 | | D | 31 |
| STOMP | 24 | | TAP | 32 |
| MODULATION | 25 | | TOE SWITCH | 33 |
| DELAY | 26 | | PEDAL in WAH mode | 34 |
| REVERB | 27 | | PEDAL in VOL mode | 35 |
| | | | PEDAL 2 (ext. expression jack) | 36 |

A new project starts with Loops track 1 live, the factory **Clean** sound and
input monitoring on. The board strip shows each switch's current action.
Under **LoopMind ▸ Board**, set **Footer board** to **Auto**, **Always show it**
or **Hidden**. Auto hides the strip in Arrange, whenever Pedalboard or Track is visible,
or when Loops and Multitrack share the screen with another pane. Press **B** for
the full board at any time.

The button marked **FBV Looper** or **FBV Pedals** shows the current board mode.
Click it, tap **FUNCTION 2**, press **Tab** or click the footer's mode badge to switch.
LOOPER is for building loops and PEDALBOARD is for playing over them. All four
named layouts stay in place when you switch. LoopMind remembers the board mode.

**The five-step workflow (LOOPER)**

1. **Pick a sound** on screen, or tap FUNCTION 2 to enter PEDALBOARD. Hold STOMP, MODULATION, DELAY or REVERB for Clean, Crunch, Lead or Ambient on the first page (in either mode). Tap FUNCTION 2 to return to LOOPER.
2. **Press A**: track 1 records.
3. **Press A** again: the loop closes and plays.
4. **Press A** again to mute the loop (it keeps running in phase, silently); **press A**
   once more and it comes back in exactly where it would be. To overdub, right-click the
   clip: **Overdub (record another layer)...**, or switch the press to OVERDUB (below).
5. **Press B** to record another track with the same sound. To start a new scene, tap STOMP, MODULATION, DELAY or REVERB, then press the track you want to record.

**LOOPER** (power-up):

| Control | Press | Hold (600 ms) |
|---|---|---|
| A, B, C, D in **TRACKS** (power-up) | Tracks 1–4 (or the page's four) of the scene: empty → record; recording → close loop and play; playing → mute; muted → unmute (in phase; press mode OVERDUB: playing → overdub, overdubbing → play); stopped → play, in sync on the launch quantisation. The pressed track becomes live. A switch on a track number not in use adds that track and records. | Undo that track's last layer; with one layer left, clear it. Layers that cannot be undone one by one (in a loop you opened, or whose MIDI you edited) stay: clear the loop to take them out. After a press that started a recording, hold 1 s to drop that take |
| STOMP / MODULATION / DELAY / REVERB | Launch scenes 1 / 2 / 3 / 4, or select an empty scene for recording, when you lift your foot. These stay on scenes 1–4 when you page tracks. | Recall presets 1 / 2 / 3 / 4 of the current page on the Input FX (no scene launches) |
| BANK ▲ / BANK ▼ | Page the tracks on A–D by four (when you lift your foot) | BANK ▲: scene switch **At loop end** ↔ **Immediately** (as HOLD FUNCTION 2). BANK ▼: redo the layer an undo took on the selected track. A hold never pages |
| FUNCTION 1 | Add a track: a new empty track is selected and monitored on the Input FX input. The sound does not change: it is the Input FX, whatever track is selected. Records nothing, the transport keeps going. At 16 tracks the status bar says so | |
| FUNCTION 2 | Switch to PEDALBOARD (when you lift your foot) | Scene switch: **At loop end** ↔ **Immediately** (the same setting as the scene menu and Settings; kept across restarts). The status bar says which is on ("Scenes: at loop end") |
| TAP | Stop all / play all. Acts when you lift your foot | Tuner (press TAP again to close it) |
| Pedal | VOL mode (power-up): input volume. WAH mode: the Input FX wah. The selected pedal target only affects the WAH position | |
| Toe switch | Flips VOL / WAH (the pedal's own CC 34 / 35 decides; the switch never flips twice) | |
| PEDAL 2 | Selected track loop volume | |

A press that starts a recording (an empty slot, recording at once or armed for the loop end; a
Multitrack punch-in) gets a longer hold: its undo comes 1.5 s after the press by default, not 600 ms,
so you can stay on the switch a moment after stamping the take in. **Settings → Record hold to undo**
sets it from 0.6 to 3 s. The take still starts on the press. Every
other hold stays at 600 ms, including the hold after the press that closes a take or starts an
overdub. The keyboard's track buttons and the computer keyboard's 1–8 work the same way.

**PEDALBOARD** is laid out like a Logic Pro pedalboard on the same Shortboard (the
stickers in the table). Every switch but FUNCTION 2 is a stompbox on the Input FX or a
**pedal target**, each with its LED in the bottom strip and on the screen:

| Row | Control | Sticker | Press | Hold (600 ms) |
|---|---|---|---|---|
| back | BANK ▲ | DLY TIME | Choose delay time for the WAH side (100-800 ms). Tap again to restore Wah. | |
| back | FUNCTION 1 | WHAMMY | Choose Whammy for the WAH side. Tap again to restore Wah. | |
| back | FUNCTION 2 | LOOPER | Switch to LOOPER | |
| middle | BANK ▼ | AUTO FUNK | Toggle Auto-Funk on release. | Previous Input FX preset (wraps) |
| middle | STOMP / MODULATION / DELAY / REVERB | TREM / CHORUS / DELAY / REVERB | Tremolo / Chorus / Delay / Reverb on or off (on the release) | Recall presets 1 / 2 / 3 / 4 of the current page |
| front | A | RECORD LOOP | Press to record or close the selected loop. Further taps mute or overdub according to press mode. | Undo the last layer of the selected loop |
| front | B / C / D | PHASER / COMP / DRIVE 2 | Toggle Phaser / Compressor / Drive 2 on press. | |
| front | TAP | DRIVE 1 | Drive 1 on or off (on the release) | Tuner (press TAP again to close it) |
| | Pedal | | VOL position: input volume. WAH position: the wah, or the aimed target (GAIN, DLY TIME, WHAMMY) | |
| | Toe switch, PEDAL 2 | | VOL ↔ WAH, loop volume (as in LOOPER) | |

**Pedal targets.** The toe switch alternates between volume and the selected target.
Tap FUNCTION 1 for Whammy or BANK UP for delay time. Tap the selected switch again
for Wah. DELAY switches the delay effect on and off. VOL always controls input volume.

**Recording in PEDALBOARD.** A starts or finishes the selected loop on press,
subject to quantization. Hold A to undo. FUNCTION 2 returns to LOOPER.

Click a stompbox name badge to choose a chain effect, one of the four plugin
inserts, a pedal target (Wah, Whammy, Gain, Delay time), a preset of the page or nothing.
LOOPER's four switches (scenes 1–4 by default) are set with **LOOPER switches** in the
view's header. The choices are kept across restarts. A switch
assigned the **Wah** effect latches it on without the toe switch, and the pedal moves it.

**The PEDALBOARD view** is drawn like the board: the thirteen footswitches in its three
rows with their stickers (back BANK ▲ / FUNCTION 1 / FUNCTION 2, middle BANK ▼ / STOMP /
MODULATION / DELAY / REVERB, front A / B / C / D / TAP), each with its LED and the
effect's key knobs (a pedal target shows what the pedal moves: GAIN the drive, DLY TIME
the time); the Input FX input and preset where the board's display is; the pedal at the
right with its VOL / WAH position, its target (→ GAIN) and value (18.0 dB). Wah sits
under the pedal. The compact **rack** below the switches holds unassigned effects
(Amp, Cab, EQ 1 / 2, Room and Input FX plug-ins). Click a card to switch it on or off.
Use its **+** badge to put it on a switch.
Clicking a switch does what pressing it does; clicking FUNCTION 2 goes to LOOPER.

**In LOOPER mode**, STOMP through REVERB show scene names, playback status and their hold. The
**PRESETS** strip below the board shows the sounds you can recall by holding STOMP–REVERB in
either mode. Use the arrows to page through saved sounds or click a sound to
recall it directly. The page follows the Input FX preset.

Older settings and saved presets pick up the new scene buttons if they still have
their original assignments. Custom assignments and learned MIDI controls are preserved.

The Input FX carries the whole effects chain (see [Mixer and effects](#mixer-and-effects)),
so an effect switch only turns that slot on or off in the Input FX and keeps
its settings; nothing is added or moved. Delay, Room and Reverb switched off ring out.
**Drive 1** and **Drive 2** start off. Their gain settings are 26 and 32 dB, both
with tone at 3.6 kHz. The output levels keep either pedal close to bypass loudness.
The factory amp gates start at 0 (off). Crunch and Lead get their gain from the amp
before either pedal is engaged. Crunch also has more bass and mids.

**The live monitor** sits 4.5 dB above a single loop at equal input levels.
The first two loops keep their full playback levels. As more tracks play into the same
output pair, the loop mix smoothly trims back. At unity faders the extra reduction is
1.8 dB for three loops, 3 dB for four and 6 dB for eight. Quiet tracks count less.
The trim leaves live monitoring, recordings, individual stems and Multitrack playback alone.

**A–D in LOOPER** control the current track page. BANK ▲ and ▼ step by four tracks.
A–D act on press and a hold undoes the last layer. In PEDALBOARD, A controls the selected loop and holds to undo. B–D switch their
effects on the press. STOMP–REVERB act on release in both modes: holding one for 600 ms
recalls the preset once and leaves the scene or effect alone.

**The pedal.** In **VOL** mode (CC 35, how the board powers up) it is a volume pedal
on the Input FX input, before recording and before the effects: heel is silent,
toe is unity, with an audio taper and a smooth (about 10 ms) response. The pedal's
readout in the bottom strip ("→ VOL 80%", "→ WAH 35%", "→ GAIN 18.0 dB", "→ WHAMMY 60%")
shows what it plays and where it is.
Rocking into **WAH** (CC 34) switches the Input FX wah on; going back to VOL
(CC 35) switches it off again.
With **Whammy** selected on the WAH side, the pedal bends pitch from heel to toe. Whammy modes: +1 oct, +2 oct, −1 oct, −2 oct, +5th, +4th, −5th, detune and
dive bomb. Its shifted sound is about 16 ms behind on average (shown in the Mixer); the dry path
has no delay.

Before this release the pedal set the track's loop playback level, which the guitar
you play and record never passes through, so it seemed to do nothing. Pedal mappings
learned in older versions (often to work around that) are dropped once; anything you
learn now stays.

A volume pedal never boosts: heel is silent and toe is unity.

Selecting or adding a track never changes the sound: every track on the Input FX
input records the same chain. B, C or D on a project with fewer tracks adds them.
A track added with FUNCTION 1 beyond track 4 is selected (you hear and can record it
from the screen), but A–D reach it only after paging to its four (tap BANK ▲ in LOOPER).
Holding A while its loop plays still undoes the previous layer: the overdub the
press started is taken back first. Undo has one level per track.

**Press to mute.** A track press on a playing loop mutes it, and the next press unmutes it:

| The clip is | A press (MUTE, the default) | A press (OVERDUB) |
|---|---|---|
| empty | record (count-in and phase-locked rules as always; a muted track is unmuted when it starts) | record |
| armed | cancel | the same |
| recording | close the loop and play (take rounding as always) | the same |
| playing | mute: a 10 ms fade, the loop keeps running in phase | overdub a layer |
| muted (playing) | unmute: a 10 ms fade, back in at the right place | overdub a layer |
| overdubbing (from the menu) | finish the layer and play | the same |
| stopped (Stop all, a scene change) | play, in sync on the launch quantisation (unmutes its track) | play |

The mute is the track's own **M** (the mixer, the track header): M, the press, the board
strip ("press to MUTE", "MUTED · press to UNMUTE") and the grid cell (MUTED) are one state, and solo
works as before (a muted track stays silent when soloed). **Settings → Mute/unmute timing**:
Instant (default), Next beat or Next bar, quantises the change to the grid; a second press
before it lands calls it off. Overdub stays on the clip's right-click menu (**Overdub
(record another layer)...**), and the press mode switches between MUTE and OVERDUB in
**LoopMind ▸ Board** (or on any control you map to *Track press: mute / overdub* in the MIDI
panel; hold BANK ▼ redoes since 5.1.0). The strip's headline shows the
current press mode and LoopMind remembers it across restarts.
Holding A still undoes: the mute its press made is taken back first.

If the board sends messages LoopMind does not know (for example Line 6's
FBV-Default preset, which sends MMC), the status bar says *FBV is not on the
LoopMind preset — load LoopMind.fbv in FBV Control*. Nothing pops up.

**Optional: your own bindings.** **MIDI / FBV** shows the board with each switch's
CC. **Learn** (or **Learn every switch...**) replaces a switch's built-in CC with
any CC, Note, Program Change or MMC message, and the drop-downs change what a
switch does. **Use the LoopMind preset** forgets every learned switch. If the board
sends one message on several of its four USB ports, the copies are dropped.

Open **Tuner** from the footer board, **LoopMind ▸ Board**, or hold TAP. The tuner reads the monitored
input before effects and fades down live monitoring while the loops keep
playing. Press TAP once, **Esc**, or **Close Tuner** to exit.

MIDI learn and the footswitches use the audio device's timeline. LoopMind
rescans for the FBV every two seconds and reopens it after a replug or sleep.

## Second board: Behringer FCB1010

A Behringer FCB1010 (EurekaPROM firmware) can sit next to the FBV. Plug it into the
audio interface's 5-pin **MIDI In**; LoopMind listens to it on any MIDI port, and the
FBV keeps working as before (it owns channel 1, CC 20–36).

**Set up the FCB once:** MIDI channel **2**. In bank 0 its switches send Program Change
1–10 (the wire carries 0–9) and its pedals the factory CCs: pedal A **CC 27**, pedal B
**CC 7**, both on channel 2. LoopMind has this map built in (`src/midi/Fcb1010Profile.h`);
or MIDI-learn any switch or pedal in the MIDI panel (a learned control replaces the built-in one).

| FCB control | Sends | Does (LOOPER and PEDALBOARD alike) |
|---|---|---|
| Switch 1–4 | PC 1–4 | Tracks 1–4 (5–8 on page 2): the same press as A–D in TRACKS (empty → record; recording → close loop and play; playing → mute, or overdub in press mode OVERDUB; stopped → play; a switch on a track number not in use adds that track and records). The pressed track becomes live |
| Switch 5 | PC 5 | Track page 1–4 ↔ 5–8 ("FCB tracks 5–8" in the status bar) |
| Switch 6–9 | PC 6–9 | Scenes 1–4 (5–8 on page 2): the same timing as the LOOPER scene buttons (at the playing scene's loop end, or at once with Scene switch: Immediately; an empty scene becomes the selected one) |
| Switch 10 | PC 10 | Scene page 1–4 ↔ 5–8 ("FCB scenes 5–8") |
| Pedal A | CC 27 | The selected track's volume fader: heel silent, halfway 0 dB, toe +12 dB |
| Pedal B | CC 7 | Master volume, the same law (heel silent, halfway 0 dB, toe +12 dB) |

Program Change has no release, so the switches are press-only (no holds). The FCB's two
pages are its own: they start on 1–4, are kept across restarts and are independent of the
FBV's A–D mode and pages, so you can use both boards at once. Pedal A follows the live
track: pressing a track switch moves the pedal to that track.

## Using the grid

- Click a cell = the one-switch cycle: empty → record → play → mute → unmute … (press mode OVERDUB: → overdub → play …)
- Right-click a cell: overdub (record another layer), clear, duplicate, halve / double length, rename, export WAV,
  import audio, **Copy loop** and **Paste loop** (also Cmd/Ctrl+C and Cmd/Ctrl+V on the selected cell).
  Drag a clip to move it, **Alt**-drag to copy. Drop WAV/AIFF/FLAC/OGG
  files from the OS onto a cell to import (several files fill the following scenes).
- Click a scene header to launch the scene; right-click to rename.
- **Loop stacks.** Drag a scene header onto a cell to put the whole scene in that one cell. On a cell in
  the scene's own column, the scene collapses into it; anywhere else it is a copy and the scene stays.
  Each loop keeps the level, pan and effects its track gave it, so the stack sounds as the scene did.
  Click the stack mark at the cell's top right to open it: each loop gets its own volume, pan and M, and
  changes are heard while it plays. Overdubbing or editing the stack's audio makes it a plain loop.
- The white outline marks the selected slot for the footswitch and keyboard. Each explicit record action targets its cell directly.
- Free mode (the default): each scene's first loop sets that scene's length and tempo,
  later takes are phase-locked whole loops (see [Loop lengths](#loop-lengths-per-scene)).
  Tempo mode records whole bars at the set tempo.

## Multitrack recording, stems and audio imports

**Multitrack** has up to 16 tracks, separate from Loops. Click a track header to select
it, double-click its name to rename it, or drag the header up or down to reorder the tracks (Undo puts
them back; not while a take records). The two buttons below the lanes add an audio track (the
waveform) or a track that plays a built-in instrument (the piano keys). Right-click a header
to delete a track and its items together. Each track has its own input, level, pan, mute, solo and **FX** chain. The **Mixer** shows the timeline tracks when Multitrack is active.

**LOOPS TARGET** or **MULTITRACK TARGET** tells you what Play and Record control. Click in
Loops or Multitrack to switch, or press **F12** to switch and reveal the other pane.
When both panes are visible, a green edge marks Loops and a red edge marks Multitrack. Dropping a loop or
file onto the timeline also targets Multitrack. While a loop is armed or recording, or a Multitrack
take is starting or running, clicking in the other pane leaves the target alone.

### Record several tracks together

1. When Multitrack is empty, click **R** to create and arm your first track. Use the buttons beside it to add audio and instrument tracks.
   A track you add comes armed.
   Choose a source in each track header. For a guitar and keyboard duet, pick your
   guitar input on one track and a built-in piano on another.
2. Click **R** to arm or disarm individual tracks. Each input records on one track at a time, so
   arming or adding a track disarms the one that shares its input. Input 2 shares with the pair 1-2.
   Instrument tracks all play the same keyboard, so one of them is armed at a time, beside any
   audio tracks. If you change an armed track's input, that track stays armed.
   Selection can move independently. With no tracks
   armed, **Record Multitrack** uses the selected track, creating the first track if necessary.
3. Position the playhead on the ruler. Click **Record 2 tracks** for the duet, or press
   **R** on the keyboard. The song starts if stopped. Each recording lane shows **REC**
   and a growing red waveform.
4. Click **Stop Recording** or press **R** again. The separate takes start and end
   together. In Multitrack mode, **Undo** removes the entire pass.

**MON** lets you hear the selected and armed tracks through their own effects.
In Multitrack, only one track monitors each input, including either side of a stereo pair.
The input trim is recorded, and the track effects apply on playback. Record arms
stay set between takes and clear when you open or start a project. Stop recording
before changing the armed tracks or their sources.

**Playing loops are captured too.** Each scene gets a timeline track holding a stack of
the loops that played, with their original timing, volume, pan and mute. Undoing the
pass also removes those stacks.

In Multitrack mode, **Space** or **P** plays or stops the song. The button left of
Play, or **Home**, stops and goes to the beginning of the selected loop. With several selected it takes
the earliest, and with none selected it takes the start of the loop region when that is on. Press again
to go to the beginning of the song. A recording ends and is kept.
The Multitrack header has **Snap** (Bar, Beat or Off), **Stop at end**, **Loop**, **Stems** and zoom.

**FBV A–D** in LOOPER board mode on the TRACKS page address four tracks in Multitrack at a time.
Press an armed track to record the group, or an unarmed track to record just that track.
The next empty switch adds a track and records on it. Press again to punch out.
In a multitrack pass, holding a switch discards only its lane's take. After the pass,
the hold still works while the recording is the latest edit. **BANK** moves by four.
PEDALBOARD mode keeps its effect controls.

### Add loops and files to the timeline

A loop, scene or scene stack you drag in from Loops arrives at its loop level sounding as it did there: its audio already has the effects it was recorded through. If its track has **Loop playback FX**, they are **printed** into the copy. The Multitrack track it lands on then applies its own chain on top (every slot starts off).

Drop audio files (wav, aif, aiff, flac, ogg, mp3 or m4a, up to 20 minutes each) onto **Multitrack**.
LoopMind places them one after another at the lane and bar where you drop them. Each item takes its file's name.

Right-click an item and choose **Split stems** to separate it into Drums, Bass, Vocals and Other.
The first split asks you to download the 84 MB Demucs model. Processing runs locally and can take
longer than the recording, especially on Windows. Use Cancel in the progress panel at the top right
to stop it. The four stems appear in a stack below the muted original and sum back to the source.
Undo removes the split. Stem splitting is enabled on macOS and Windows x64 (CMake option `LOOPMIND_STEMS`).

## Perform rack

Looper and Pedalboard show the same Input FX cards in the same order, including
bypassed effects. Assigning an effect to a Pedalboard switch takes it out of both
racks. Looper quick switches leave the rack unchanged. Wah stays under the expression
pedal in Pedalboard. In Looper, **+ FX** lets you enable any effect, find its card
if it has one, or open the Input FX editor. Click a card to toggle bypass.

When the rack fills, use the side arrows or scroll over the rack to change pages.
Scrolling over a rack knob leaves its value alone. Drag the knob to change it.
Tall pedal tiles spread their controls over two rows. The display names the current sound and the switch to hold to recall it.

## Project history and audio export

Use the LoopMind menu or **Ctrl+Z** and **Ctrl+Y** (**Ctrl+Shift+Z**) for loop, mixer and
timeline edits. Finish recording first. Restoring a project edit stops playback, disarms
Multitrack and resets the individual layer undo buffers. During a performance use the pedal
hold for layer undo. History stays in memory for this session and resets on New, Open or
sample rate conversion. It keeps up to 32 states with a soft 512 MB audio budget.

The LoopMind menu names the export source. In Looper, select a scene to render one pass
of its longest loop. Shorter loops repeat. Multitrack renders from zero to the last item end.
Both stop at that boundary, including any effect tails still sounding there.

- **Mixdown to stereo WAV** renders the mix through its buses and output effects, summing
  hardware output pairs to stereo. The click, live monitoring and Stream copy are excluded.
- **Export track stems** creates a folder of aligned stereo WAVs for tracks with audio.
  The files include track processing, pan, fader and mute/solo settings before shared buses
  and outputs. Bus and master processing can make a mixdown sound different from summed stems.

**Stems**, in the Multitrack header, keeps a set ready for another DAW. While it is on, each Save also
writes one WAV per track with audio to the **Stems** folder in the project, all exactly the same length:
from the start of the song to the bar line after its end, plus one bar for effect tails. Put them all at
bar 1 and they line up. `stems.txt` beside them gives the tempo and time signature.
- The files have each track's effects, pan and fader. Track mutes and solos are ignored, so no track is
  left out by accident; muted items stay silent. The click is never included.
- Your takes and the timeline are not changed. A mark in the ruler shows where the stems end.
- Each Save replaces the last set, and removes the file of a track you deleted or renamed. Your own files
  in the folder are kept; one with the same name as a stem gets a number. With an empty Multitrack, or
  a take that could not be read, the last set stays as it is. The switch is saved with the project and starts off.

For an export, choose a destination folder. Rendering uses a separate engine and writes 32-bit floating-point
WAVs at the project rate. Existing names get a suffix. Each WAV must fit under 4 GB.

## Mixer and effects

Open **Mixer** from the top bar, or press F9 or X. The mixer follows the selected loop or multitrack channel when opened.

Open **Mixer** (X; X again closes it) to choose each track's input, trim, output or group bus, and post-fader send. Track volume (header slider and mixer fader) is 0 dB in the middle, with up to +12 dB above it to lift a quiet track and silence at the bottom. Double-click a track volume for 0 dB. Projects saved before this keep their levels. The track and mixer input menus group mono, stereo, and S/PDIF choices by the interface's channel names. Group buses sum tracks and can feed another bus or a hardware output pair. Output strips and the master control the hardware mix. The click keeps its own destinations.

**Stream out** (the last strip, or **Stream** in the mixer header) copies one output pair's mix to another pair for Zoom, Discord or a stream. It has its own level, mute and meter, and leaves out the click unless you tick **Include click**. With a Focusrite Scarlett, send it to the S/PDIF pair and, in Focusrite Control, route that playback to Loopback 1/2; the call app then records the Scarlett's Loopback inputs. Stream out saves with the project.

**Top bar.** The first row holds the LoopMind menu, click, transport, position,
tempo, time signature, current target, board mode and levels. Loops mode also shows
Free / Tempo and the count-in when applicable. MIDI and device details appear
when space allows. The second row holds [layouts and panes](#layouts-and-panes).

The **CPU** icon shows the audio processing load. Its letters turn yellow when
processing uses at least 80% of the time available for an audio block and red
when it uses the full time or overruns. Hover for the average, recent peak and
overload count. Click to open Audio Settings. In compact windows the icon sits
beside the layout controls.

**IN** shows the selected track's input meter above the monitor level. **OUT** controls
the same master level as the mixer's **Master** strip and fader 9 on an Oxygen keyboard.
Double-click it for 0 dB, or raise it up to +12 dB. The project stores the master level.

**Input FX.** Open **Input FX** in the Mixer or click the pedalboard display to choose an input, adjust trim or change the live sound. The board's presets, switches, TAP and expression pedal control this shared chain. Tracks on that input record the processed sound. Changing a preset later affects the next take. A track on another input records that input dry.

**Loop playback FX.** Click **FX** on a track in Loops to open its effects stack. Pick an effect and switch it on or choose a preset. The first edit creates a playback override for all loops on that track. Its **FX** button lights up. The editor follows track selection and the project remembers each track's settings. **Reset FX** plays the loops as recorded again.

- A loop has the effects it was recorded through in its audio, on an instrument track as on an audio track. Playback FX process that recording without rewriting it.
- An instrument loop holds its instrument's effects, plugins and pan as you heard them, every knob move included. Changing them later affects the next take. With **Live FX** off (Mixer, **Instrument** tab) you hear and record the instrument without them.
- Live monitoring, the pedalboard and new recordings stay unchanged. Open the full **Mixer** to change live instrument effects. In **Multitrack**, **FX** opens the timeline track's own chain.

Projects from older versions are converted when they open: each loop that played through effects is rendered once through them, so it sounds the same, and its notes stay with it. The original project is not changed; LoopMind saves a converted one as a copy in a new folder. If a project is ever saved over an older one, that one is first kept whole in `backup-before-6.6` (a LoopMind 4 project: `backup-before-5.0`) inside the project folder. When a plugin, an amp model or a cabinet IR is not on this computer, a message lists the loops that were converted without it: open the original on a computer that has it to convert them fully. The same message names loop stacks that became one loop (their layers stay in the original) and any loop that could not be converted yet. Such a loop stays in the project and is tried again at each open; when its cell has another loop by then, it goes to a free cell of its track, and the message says which. Older versions do not open a project saved by LoopMind 6.6.

On an instrument track, what you turn or switch while you record is in the take. The board's pedal (wah position) sweeps the Wah of the Input FX, and the sweep is in what you record.

In the full **Mixer**, click a channel name or its FX button to edit its effects. An audio channel on the pedalboard input opens **Input FX**. The **Instrument** tab holds sound selection, **Live FX** and **Duplicate track**.

**Vocal FX (VOX).** Click **VOX** on a Loops track's header to sing through that track. Its input then skips the
Input FX and goes through the track's own vocal chain: High-pass → Compressor → EQ → Whammy (pitch) → Vocoder →
Drive → Chorus → Delay → Reverb. You hear and record it that way, in stereo; loops already recorded never change.
Turn **MON** on to hear yourself, and choose the microphone as the track's input. Right-click VOX (or track menu >
**Vocal FX**) for ready-made sounds: Clean vocal, Vocoder, Robot, Vocoder choir, Whisper, Doubled, Fifth above,
Octave below, Slapback, Echo and hall, Telephone, and **Raw mic (no effects)**, which hears and records the
microphone exactly as it comes in. **Reset to the original …** in the same menu brings the style you chose back as it
came, whatever you turned since. **Edit vocal FX…** there opens the chain in the mixer. Click
VOX again to switch it off: a track on the Input FX's input goes back to the Input FX, one on another input records dry.
The vocal settings stay with the track and are saved with the project.
VOX cannot change during a take, and an instrument track has none. A Multitrack track has the same **Vocal FX**
submenu: a style there replaces the track's effects, and Off puts the usual chain back.

**Vocoder.** It makes a synth say your words. **Key**, **Chord** and **Octave** choose what the synth plays, **Sound**
its tone, **Formant** makes the voice smaller or larger, **Consonants** lets s and t through, and **Release** smooths
the words together. With **Keyboard** on and VOX on, MIDI keys play the vocoder's chord while that Loops track is
selected; the last chord stays after you let go, and turning Key, Chord or Octave returns to the knobs. You can also
add Vocoder to a group bus or an output from the effect library; it then plays the knobs' chord.

**A vocoder instead of an instrument.** In **Keys**, **Vocoder**, **Robot** and **Choir** are among the Synths (in a small
pane only Vocoder: ◀ and ▶ step to the others). Pick one
and the track sings: it takes its microphone again in place of its instrument, and the keys choose the notes. The
five knobs in Keys, and the same five on your keyboard, turn **Formant**, **Consonants**, **Release**, **Mix** (your
own voice at the left, all vocoder at the right) and **Reverb**. **Reset** brings that sound back as it came, with its own
chord instead of the last one you played. **Edit** opens its key, chord and effects in the mixer. **None** is the plain
input again. The same sounds are in the track's source menu and the mixer's **Instrument** tab.

**The Input FX, every instrument track and every Multitrack track have the same chain, always loaded, in this fixed order:** Whammy → Wah → Auto-Funk → Compressor → Drive 1 → Drive 2 → Amp → Cab → EQ 1 → EQ 2 → Phaser → Chorus → Tremolo → Delay → Room → Reverb. The FX stack opens with details collapsed and shows active effects in signal order. Click an effect name again to collapse its controls. Choose **+ FX** to see all slots. Click a name to inspect its controls without changing the sound, even while bypassed. The arrow keys move between slots. Use the power icon or the editor's **On / Off** switch to change what you hear. Green power icons indicate active effects and the outline marks the one being edited. A new Multitrack track starts with all effects off. Group buses and outputs have a freely ordered chain. Pick an effect from the grouped library, use **+ FX** to add another, and use the editor's arrows to move the selected effect earlier or later. Projects from before the fixed chain are rebuilt into it when opened; anything with no slot (a High-pass, a third Drive ...) is named in the status line. Track, bus, output settings, and their effects save with the project.

**Amp** and **Cab** turn a dry DI guitar into an amp sound with no added latency at the cab and a few samples (reported) at the amp's 2x oversampler. Amp voicings: Clean, Crunch, Lead, Modern high gain and Bass, each with Gain, Bass, Mid, Treble and Master. Cab models: 1x12 and 2x12 open back, 4x12 closed (modern and vintage), 1x10 combo and 4x10 bass (designed responses); eight measured cabinets from Adventure Kid's AK-SPKRS pack (CC BY 4.0), built into the app: **AK US 2x12 Vintage open**, **AK US 4x12 80s**, **AK US 4x12 Modern**, **AK US 4x12 Modern warm**, **AK UK 4x12 Vintage**, **AK UK 4x12 80s**, **AK UK 4x12 Modern** and **AK Lo-fi radio** (the names describe their measured response); plus **User IR**: click **IR…** to load a WAV/AIFF/FLAC impulse response. It is copied to `%APPDATA%\LoopMind\IRs`, trimmed to 2048 taps and resampled off the audio thread.

Effect types: Gain, High-pass, Drive, Chorus, Delay, Reverb, Wah, Amp, Cab, Compressor, EQ, Room, **Vocoder** (above), **Phaser** (4 or 6 all-pass stages: rate, depth, feedback, stereo spread), **Tremolo** (rate, depth, sine to square, free or synced to the scene tempo in 1/2 to 1/16 notes, mono or stereo), **Auto-Funk** (an envelope filter: band or low-pass, sweeping up or down, with sensitivity, attack, release, range and resonance) and **Whammy** (a pitch shifter for the pedal). All of them add no latency except the Whammy's shifted signal.

**Presets** in the Effects header sets the chain to a factory preset (Clean, Crunch, Lead, Ambient) or one of yours, and saves the current chain as a preset in `%APPDATA%\LoopMind\presets`. On the FBV, hold STOMP, MODULATION, DELAY or REVERB (either mode) to choose one of the four presets on the page or hold BANK ▲ / ▼ in PEDALBOARD to step through the factory presets and then yours. A preset saved before the fixed chain is mapped onto it; what has no slot is left out and named. Projects that used a removed factory preset (Funk, Blues, Modern High Gain, Slapback, Acoustic-ish, Bass-ish) still open with their sound: the project stores the effects themselves.

Right-click a track name in **Loops** or open its **…** menu and choose **Delete track**. Confirm to remove a track with loops. **Undo** restores the track and its recordings. At least one track stays in the grid.

**Duplicate track** (under **Instrument** in the mixer, or right-click a track header, or MIDI-learn "Duplicate selected track") adds a track with the same input, routing, levels and monitoring and no clips. The copy keeps the source's recording input, playback FX override and any instrument with its live settings.

Overdub layers share their stack's playback level. The Looper balances playing tracks per main output pair, excluding muted tracks and tracks silenced by solo. The hardware outputs end in a soft limiter, transparent up to -1 dBFS, so a hot sum is rounded off instead of clipping. The click and live input monitor retain separate levels.

## Instrument tracks and MIDI keyboards

Every track in **Loops** and **Multitrack** has a source button showing its input or sound.
Click it to choose a mono input, stereo pair or instrument. Click the **keyboard icon**
beside it to switch to your last built-in instrument, or the **waveform icon** to
return to your previous audio input. Your clips stay in place. Stop recording before
switching sources.

**Multitrack** records a built-in instrument's stereo audio. The project remembers the
sound and you can undo the switch between audio and instrument. In Multitrack mode,
your keyboard plays the armed instrument, or the selected instrument if
no instrument track is armed. Armed audio tracks do not change that. One instrument track is armed at a time.
During recording, the keyboard plays the instrument being recorded, or the selected one if the take is audio only.
The **Keys** pane shows the receiving tracks in Multitrack by number, name and sound.
Change a Multitrack sound in the track header.

**Loops** also supports plugin instruments. The **Instrument** slot in the Mixer
has **On / Off**, previous and next sound, **Pan**, five knobs and **Edit**. **Pan** places the
instrument itself and is recorded with the take; the track's own pan in the Mixer moves its
loops. Double-click it for the centre. For a built-in
sound, Edit opens the instrument panel, where **All keyboards** follows the selected
instrument track and a named keyboard always plays that track. For a plugin it opens
the plugin editor. **None** restores the audio input and, if you switched this session,
the track's earlier effects. Right-click a Loops header and choose **Add a new
instrument track** to keep the current track as it is.

When no Multitrack instrument receives the keyboard, **Keys** shows the Loops instrument
picker. It edits the selected instrument track or the track the keyboard plays.
The sounds are to the left of the keyboard, a small button each under **Pianos**, **Organs**,
**Synths**, **Moog-style** and **Pads / Drums**. Hold the mouse over one for its full name. **None**
records the audio input again. Your plugin instruments follow the built-in sounds; when they do not fit
there, **Plugins** beside **None** opens and closes their list. On a screen too low for all
of them the groups are buttons, and the sounds of the one you click show below. To the right are the previous and next sound, **On / Off**, **Edit**, **Pan** and the
sound's knobs. The **+** button with the piano keys adds an instrument track with the
last sound chosen. **Pads & mapping** holds the pads and mapping tools. The pane stops
shrinking where all of this still fits, so it never scrolls. If the window is too small for the
panes you show, it grows.
To step sounds from the keyboard, click a button or
encoder in the Keys view and choose **Action > Next instrument preset** (or Previous); the
same actions are in the MIDI learn panel for the FBV.

**LoopMind includes 28 instrument sounds.** Concert Grand plays stereo recordings
of a Yamaha C5 at 16 different strike velocities. Try the same phrase softly and
then with more weight. Hold the sustain pedal to let the bass ring across chords.
Recorded hammer releases and string resonance add detail as you lift your fingers.
Bright and Mellow Grand retain their modelled sound. Each instrument has its own
output trim and stereo peak guard. The track fader sets the level in the mix.

The installer includes an adaptation of Alexander Holm's
[Salamander Grand Piano v3](https://github.com/sfzinstruments/SalamanderGrandPiano)
under [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/).
See [the sample credits](../assets/piano/NOTICE.txt) for attribution and changes.
Keep `ConcertGrand.zip` with the app when copying a Windows build. If the bank
is missing, Concert Grand uses the modelled piano. Developers can rebuild the
bank from the source FLACs with [pack-grand.py](../tools/piano/pack-grand.py).

**Edit the notes of a take.** Right-click a loop played on an instrument and choose **Edit MIDI...**
to move, add, delete, lengthen and quantize its notes. A loop is always audio: what you played, with
the effects, the pan and every knob you turned. An edit records the loop again from its notes, with the
sound as it is set now, so moves you made while playing are not in it. LoopMind asks first when the loop
holds something its notes do not describe, such as a guitar overdub. **Undo** in the editor puts the
recording back exactly as it was. The notes are read-only while the track has no instrument, its
instrument is off, or a plugin it needs is missing.

The first edit of a loop waits while another loop records, because the project's **Undo** cannot keep
the recording until that is over. The editor says so, and the edit goes in by itself afterwards. Choosing
**Edit MIDI...** on another loop keeps a waiting edit; only **Close**, pressed again after the editor says
so, leaves it out. A save waits until an edit is in its loop. When it cannot get there, for example because the
audio device is not running, LoopMind asks: **Save without it**, or **Cancel** and nothing is saved.

**Quantize** sets loop boundaries. Individual notes keep their timing within
each audio buffer, including the spacing in a rolled chord. Recording compensates
for the MIDI collection buffer and audio output latency.

- **Pianos & keys** includes Concert, Bright and Mellow Grand, Tine, Suitcase and Reed EP,
  and Jazz, Rock and Full Organ. Use the mod wheel to change rotary speaker speed.
- **Synths** includes Analog Pad, String Ensemble, Super Lead, Poly Lead, Sub Bass,
  Analog Bass, Pluck Keys and FM Bell.
- **Ladder synths** includes Ladder Bass, Mono Lead '70s, Sync Scream Lead, Ladder Brass
  and Wobble Pad.
- **Pads** includes Analog, Acoustic and Electro Kit, Pad Bass Notes, Pad Chord Stabs
  and Drums + Heavy Bass.

In Loops mode, the keyboard **pads** play their own pads track (Keys view: **New pads track**), whatever
track the keys play; switch the pad sounds from the keyboard or the Keys view.

**What you press decides what a new take records.** The pedalboard (FBV or FCB1010) records your
input: the track is an audio track in that scene. A keyboard (track buttons such as the Oxygen's
B1–B8, the computer keyboard's 1–8, or a control you learned) records an instrument: the one the
track already has in that scene, else the instrument your keys play, else the nearest one in the
project, else the default sound. The record button, Space and a click on a cell record what the
track is. Overdubs never change the loop's kind. Hold to undo, or cancel an armed take, and the
track gets back what it had.

**Every scene keeps its own track settings.** A track can be an instrument in one scene and audio
in another. Mute, the instrument with its knobs and keyboard, and its effects belong to the scene
that plays; the mixer, the track headers and Keys show that scene's. Name, volume, pan, solo, input,
output and sends are the same in every scene. A new scene starts with the settings you see now.

A new track started from a keyboard is an instrument track in every scene, playing the keys'
instrument (the default sound when they play none). When the keys' track was bound to that keyboard, the new track takes the binding. The FBV's
switches and **Add audio track** always add an audio track that records the input chain.

**Tracks and their numbers.** A new project has an audio track on 1 and an instrument track on 5.
The number beside a track's name is the switch that plays it: 1 to 4 are A to D, 5 to 8 are A to D
one page up, and a keyboard's track buttons go the same way. The three buttons in the corner of
Loops add an audio track (the waveform: the lowest free number), an instrument track (the piano
keys: the lowest free number from 5 up) and the click track (the metronome). Pressing a switch or a
keyboard's track button whose number is free adds that track and starts recording it.

Drag a track's header or name up or down to reorder tracks. The numbers in use stay the same and
the tracks move over them with their loops, sounds, effects and settings. Stop playback first; Undo
puts them back. Deleting a track frees its number and leaves the others where they are.

**Keys** (under Panes or F8) shows the connected keyboard drawn as it looks, with what
every fader, knob, encoder, button and pad does and their live values. Click any control to
assign it or **Learn** it. A **Pan** knob pans the instrument the keys play, and the take has
it; with no instrument it pans the selected track. Layouts: **Oxygen 49** (MKV in Preset mode: faders 1-8 track
volumes, fader 9 master, knobs 1-5 the instrument's knobs, press B1–B8 to cycle tracks 1–8,
hold for 600 ms to undo the last layer, or clear the loop when it has only one (1.5 s by default after a press that started a recording, set in Settings), button 9 play / stop all,
transport Stop / Play / Record, Loop = next pad sounds;
its pads send the keys' own channel 1 notes, so they play as keys until **Pad mode** is
turned on in the Keys view's pads menu, which makes notes 36-51 play the pads), **MiniLab 37**
(knobs 1-5 the instrument, faders 1-4 track volumes, main encoder selects the track,
Shift + main encoder the pad sounds, click records / plays the slot, pads A and B),
**KeyStep 37** (Arturia KeyStep 37 mk2; its 4 knobs in 4 banks, stepped by the MIDI CC button, which
LoopMind cannot see, so the Keys view shows a bank chart: A = track 1-4 volume, B = instrument
knobs 1-4, C = knob 5, pan, selected-track volume, master volume, D = track 5-8
volume; the touch strips play the instrument; from the manual, not measured on a unit),
**KeyStep** (the original 32-key Arturia KeyStep: no assignable knobs, pitch / mod strips always
play the instrument; Record / Play / Stop send MMC by default and run Cycle / Play-Stop all /
Stop all, or Learn them if set to CC in MIDI Control Center; the Hold button: set Hold Switch
Function = Sustain, Mode = Gate, Sustain Message CC = 102 in MIDI Control Center; tap = next
track (after the last one, adds an empty instrument track), hold = undo; CC 64 stays sustain; from the manual,
not measured on a unit) and **Generic**. The layout is chosen from the MIDI device name (pick another in the Keys view);
each keyboard keeps its own learned map. Both can be connected at once. The Oxygen 49 MKV map
is measured on two presets (Dec 5: the full map; Dec 14: faders 1-2 and their buttons): **Pads &
mapping > Keyboard preset** is Auto (the map is found from a control only one preset's map has, and
remembered) or one preset for good. The MiniLab's factory MIDI numbers are best guesses: learn any control that
does not respond.

The FBV never plays notes and keyboards never trigger the board's switches. The ports of one
device are one entry in **Audio / Settings** (the FBV's four ports show as one
**FBV Shortboard MkII**). A keyboard plugged in for the first time is enabled automatically.

## Plugins (your own VST3 / AU effects and instruments)

LoopMind hosts the plugins you already own: **VST3** on Windows and macOS, **Audio Units**
on macOS (no VST2, no CLAP). It never downloads anything.

- **Finding them.** At startup LoopMind looks for new or changed plugins in the background
  (Windows: `C:\Program Files\Common Files\VST3` and `%LOCALAPPDATA%\Programs\Common\VST3`;
  macOS: `/Library/Audio/Plug-Ins/VST3` and `~/Library/Audio/Plug-Ins/VST3`, Audio Units from
  the system). Each plugin is checked in a separate process, so one that crashes or hangs
  while loading is blacklisted instead of taking LoopMind down. **Plugins…** in the transport
  bar shows what was found, the scan status, **Rescan all**, extra folders you add, and the
  blacklist with **Retry**.
- **Effects.** In the **Mixer**, select **Input FX**, an instrument track, a group bus or an
  output and open **Plugins** → **Add plugin** (up to 4 per strip). Search by name, maker
  or format. Use the arrow keys and Enter, double-click a result, or choose **Insert**.
  Escape returns to the plugin slots. **Manage** opens the scanner. Looper audio
  tracks and Multitrack tracks take no plugins; a plugin for the guitar goes on the Input FX.
  On the Input FX or an instrument track a plugin sits **Pre-amp** (after the Compressor),
  **Post-cab** (after the Cab) or at the **End** (after the Reverb) of the fixed chain. Each
  row has **On/Off**, **Edit** (the plugin's own window), **Remove**, its latency and its
  status. In the PEDALBOARD view an Input FX plugin can be put on any PEDALBOARD switch or
  LOOPER switch (Plugin 1–4).
- **Instruments.** Plugin instruments appear after the built-in sounds in a Loops track's
  Instrument slot (Mixer effects panel), **Plugins** in the Keys picker and the instrument
  panel (**Edit** / **Plugin editor** opens their window). They play from your
  keyboards exactly like the built-in instruments; the FBV never plays notes.
- **Timing.** A plugin's latency is compensated when you record, so loops played through it
  stay in time; switching it off keeps the same timing. A plugin that outputs invalid audio
  (NaN, or absurd levels) is switched off with a message; one too slow for the audio buffer
  shows an overload warning.
- **Saving.** Projects and your FX presets keep each plugin and its settings. A project
  opened on a machine without the plugin shows **Missing: <name>**; audio passes through
  and the settings are kept for when it is installed again.

## Click and count-in

Click the time signature in the transport to choose the accent pattern, click sound, and subdivisions.
Open the **Tempo** dropdown and choose **No count-in** or a count-in of 1–4 bars.

**Click track.** The metronome button with a plus in the corner of Loops shows the click as a track,
in a slim row under the tracks and as a strip in the Mixer. The click is then on or off per scene
with **M**, **S** solos it, and it has level, pan and output in the Mixer. The transport's click button
and the row's **M** are the same switch. Soloing a loop silences the click. Adding the track never
starts playback, and **Delete click track** in its menu leaves the click as it was.

In Multitrack the click has a slim row under the ruler that is always there. The metronome button at its
right end turns the song's click on or off; the loops' click stays as it was. While it is on, the row
shows its level, **M** and a tick on every beat, and it plays along the song, wherever you move the
playhead. **M** is the song's own, apart from the scenes' mutes. While Multitrack is the target the click
button at the top starts and mutes the same click, without starting the loops. The level is the same one everywhere. The click is never
in a mixdown, stems or any other export.

Count-in uses the click even when the regular click is disabled. Send it to up to four mono or stereo
destinations with separate levels. They are saved per audio interface and stay across restarts, new or opened projects and device restarts. Scarlett 18i20 defaults to outputs 7/8, Scarlett 8i8 to 3/4, and other
devices to 1/2 when available. Use **Audio / Settings** to enable the outputs you want to send to.

## Keyboard shortcuts (mirror the footswitch actions)

**Playing without the board.** The keys to the right of the keyboard's centre are the FBV, laid out like it (player's view). Each key presses and releases its switch, so holds, the board view (B) and the tuner work exactly as on the board, including any switch you learned to another binding:

| Board row | Keys | Switches |
|---|---|---|
| Back | Y U I | BANK ▲, FUNCTION 1, FUNCTION 2 |
| Middle | H J K L ; | BANK ▼, STOMP, MODULATION, DELAY, REVERB |
| Front | N M , . / | A, B, C, D, TAP |
| Pedal | [ ] and ' | pedal down / up (eight steps), toe switch |


| Key | Action |
|---|---|
| Space | Cycle the selected loop in Loops mode, or play / stop in Multitrack mode |
| R | In Multitrack mode, start or stop recording all armed tracks, or the selected track if none are armed |
| 1–8 | Press to record / play / mute (or overdub) on track N in the selected scene. Hold 600 ms to undo that track's last layer, or clear the loop when it has only one (1.5 s by default after a press that started a recording, set in **Settings → Record hold to undo**). |
| S | Stop the selected Loops track, or split at the playhead in the Multitrack pane |
| Esc | Close the tuner or board if open. Otherwise stop the song in Multitrack mode or all loops in Loops mode |
| Ctrl+C / Ctrl+V (Cmd on macOS) | Copy the selected loop / paste it on the selected cell (Loops) |
| Ctrl+Z / Ctrl+Y (Ctrl+Shift+Z) | Undo / redo project edits across views. Pedal holds still undo the most recent layer or take |
| ↑ ↓ | previous / next track |
| ← → | previous / next scene |
| Enter | launch selected scene |
| Home | Multitrack mode: stop and go to the beginning of the selected loop or the loop region. Again: the beginning of the song |
| Ctrl+Alt+L (Control+Option+L on macOS) | Multitrack loop region on / off, also on the Oxygen 49 Loop button. Shift-drag the ruler to set the range. Recording keeps every pass as a separate take in a stack on its track. The range is locked while recording |
| Tab | Switch the board between LOOPER and PEDALBOARD |
| B | show / hide the FBV board |
| F12 | Switch the transport between Loops and Multitrack and reveal its target |
| F6 / F7 / F8 / F10 / F11 | Toggle Loops / Pedalboard / Keys / Multitrack / Track, or switch directly to that view in Focus |
| F5 | Outside Focus, cycle the visible panes through columns, side by side and stacked |
| C | start or mute the click |
| T | tap tempo |
| E | expression pedal target (volume / feedback) |
| P | transport play / stop |
| X or F9 | open the mixer (X again closes it) |
| Delete | clear selected slot |
| Ctrl+S / Ctrl+Shift+S / Ctrl+O / Ctrl+N | save / save as / open / new project |

## LoopMind Stack (AU / VST3)

Stack is a small effect plugin for your DAW. It does what LoopMind does inside its own mixer:
headroom on the loops, a lift on the live guitar, and a soft limiter on the output, with one
setting shared by every Stack in the project instead of a Gain and a Limiter on each track.

- **Setup:** put Stack with role **Live** on the guitar track, role **Loop** on each loop track
  (or on a summing stack), and role **Bus** on the stereo out.
- **Groups:** Stack instances with the same group number (1 to 8) are linked. Changing the Loops
  trim, Live trim, Bus trim, limiter or ceiling in any one moves all of them. The first instance
  loaded from a saved project sets the group; later ones follow it. Defaults: Loops -1.5 dB,
  Live +1 dB, Bus 0 dB, limiter on at a -1 dB ceiling (Bus role only).
- **Meters:** the loudest Loop and Live instance, the Bus output, and how much the limiter is
  working.
- **No latency.** Mono and stereo.
- **Caveat:** linking works only when the host loads every instance in one process. If the host
  runs plugins in separate processes (for example Logic with out-of-process Audio Units), the
  instances cannot see each other; Stack says so after a few seconds alone, and you set each
  instance by hand.
- **Download:** Stack is its own project with its own version and releases (tag `stack-v<version>`),
  not part of a LoopMind release. See `plugins/stack/README.md`.
- **Build:** `cmake -S plugins/stack -B plugins/stack/build && cmake --build plugins/stack/build`
  (AU on macOS only), or with the app: `cmake --build build --target LoopMindStack_AU LoopMindStack_VST3`
  (turn it off with `-DLOOPMIND_BUILD_STACK=OFF`).
- **Install by copying:** macOS `~/Library/Audio/Plug-Ins/Components` (AU) and
  `~/Library/Audio/Plug-Ins/VST3`; Windows `%COMMONPROGRAMFILES%\VST3` or
  `%LOCALAPPDATA%\Programs\Common\VST3`.

## LoopMind Pedalboard (AU / VST3)

Pedalboard is the PEDALBOARD of this app as an effect plugin for Logic and other DAWs: the guitar chain
(amp, cab, your own NAM capture, the 16 effects), the thirteen footswitches and the expression pedal of
the FBV Shortboard MkII, on the same screen. No looping, no tracks. It exists because a DAW's controller
assignments stick to one track and plugin slot and break when the FX stack changes: here the footswitch
assignments live inside the plugin, by effect id, never as host parameters.

- **FBV.** On macOS the plugin opens the FBV's MIDI port itself (CoreMIDI shares ports) and answers
  whichever track is selected ("Listen to the FBV directly", on by default there); host MIDI always works
  (the only way on Windows, where a MIDI port is exclusive, and off by default there).
- **Instances link** like Stack's: one is LIVE and answers the FBV's port, the others keep their own sound.
  The Live button, a click on one of its switches or host MIDI from a board control arriving at it moves
  live; closing the live one hands live to the most recent.
- **Presets** are the app's: its factory sounds and presets folder, Import / Export, switch table included,
  and the FBV mapping can be taken from LoopMind. NAM captures are yours; none is bundled.
- **Download / build:** its own project with its own version and releases (tag `pedalboard-v<version>`),
  not part of a LoopMind release. See `plugins/pedalboard/README.md`;
  `cmake --build build --target LoopMindPedalboard_AU LoopMindPedalboard_VST3` with the app
  (`-DLOOPMIND_BUILD_PEDALBOARD=OFF` turns it off).

## Files

- **Save** writes project.loopmind and 32-bit float WAVs together in one project folder.
  Choose **LoopMind > Default project folder** to set the parent folder. Use **Save As** for a new copy.
  Recovery copies appear under Unsaved-... in the parent folder. Open their project.loopmind
  after a crash. Confirming discard removes the current recovery copy and keeps earlier named saves.
- Settings (audio device, click destinations, MIDI mappings and inputs, calibration):
  `%APPDATA%\LoopMind\settings.json` (Windows), `~/Library/Application Support/LoopMind/settings.json`
  (macOS), `~/.config/LoopMind/settings.json` (Linux).

## Updates

LoopMind updates itself the way MindSuite does: from one fixed feed,
`https://github.com/chere005/LoopMind/releases/download/LoopMind-updates/latest.json`.

- It looks about 20 seconds after launch and every 12 hours (**About LoopMind > Check
  automatically**), or when you click **Check for updates...** there.
- It asks first. While the transport runs or a take is recording, a small badge appears at the
  top right instead of a dialog. **Skip this version** stops the prompts for that version.
- It downloads only after you click **Download**, and installs only after **Restart to update**.
  That never happens while the transport is running or anything is recording. An unsaved session
  is offered **Save** first.
- Every download must match its size and SHA-512, carry an Ed25519 (minisign) signature from the
  LoopMind update key for exactly that version, come from this repo's releases, and be newer than
  the running copy.
- **Windows:** the update is the per-user installer (`%LOCALAPPDATA%\Programs\LoopMind`, Start-menu
  shortcut, uninstaller in Apps, no admin). It runs silently, and LoopMind reopens. Only a copy
  installed by that installer updates itself.
- **macOS:** the update is the zipped, Developer ID signed and notarized `LoopMind.app`. LoopMind
  checks the bundle id, Team ID, hardened runtime, notarization and version, then swaps the app
  and reopens. This works only from a writable folder such as /Applications (not the disk image).

## Licences and credits

[LoopMind copyright](../COPYRIGHT.txt) and the third-party notices are accessible
from **About LoopMind**. The Windows installer shows the licence before installation.
`LoopMind.txt` and `ThirdPartyNotices.txt` ship in
`LoopMind.app/Contents/Resources/Licenses` on macOS and in the `Licenses`
folder beside the executable on Windows and Linux. The Stack and Pedalboard
ZIP archives each include `LICENSE.txt` and `ThirdPartyNotices.txt` beside
`Install.txt`. The notices link to the plugin's source for that release.

The AK cabinets are impulse responses from **AK-SPKRS by Adventure Kid**
(https://www.adventurekid.se/akrt/free-reverb-impulse-responses/), licensed under
CC BY 4.0 (http://creativecommons.org/licenses/by/4.0/). Eight of the pack's files are
embedded unchanged in `assets/ir/ak-spkrs`; LoopMind folds them to mono, trims their
pre-delay and tail, resamples them, caps them at 2048 taps and normalises their level
when it uses them. The credit and licence notice are in About LoopMind and
`ThirdPartyNotices.txt` (`assets/ir/ak-spkrs/NOTICE.txt`).

Plugin hosting uses the **Steinberg VST3 SDK** that JUCE bundles (SDK 3.8, MIT licence,
"Copyright (c) 2025, Steinberg Media Technologies GmbH"; JUCE edits two of its files for
clang-tidy). MIT is compatible with AGPLv3; its notice is in `ThirdPartyNotices.txt`
(`juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt`). VST is a registered
trademark of Steinberg Media Technologies GmbH. Plugins you load are separate programs under
their own licences.

LoopMind is free software under the **GNU Affero General Public License v3**
(AGPL-3.0-only); see [LICENSE](../LICENSE). It is built on JUCE 8, used under its
AGPLv3 option, and on Windows the Steinberg ASIO SDK, used under its GPLv3 option
(GPLv3 section 13 permits combining it with AGPLv3 code). Anyone distributing a
modified LoopMind must offer its complete corresponding source under the same licence.
