# LoopMind

A minimal, cross-platform DAW built around one thing first: a **loop grid you record
and overdub into in real time**, driven from a foot controller (Line 6 FBV Shortboard
MkII) while playing guitar. Design: [docs/DESIGN.md](docs/DESIGN.md).

- C++20, JUCE 8.0.17 (pinned, fetched by CMake), standalone app
- Windows: ASIO (Focusrite Scarlett etc.) with WASAPI fallback; macOS: CoreAudio;
  Linux: ALSA (+ JACK when its headers are installed)
- Lock-free real-time engine (no allocation, locks, logging or I/O in the audio
  callback), offline sample-accurate tests

## Build

### Windows (Visual Studio 2022 or Build Tools, no admin needed)

```powershell
.\build.ps1             # loads vcvars64, configures (first run downloads JUCE), builds Release, runs tests
.\build.ps1 -Clean      # from scratch
.\build.ps1 -SkipTests
.\build.ps1 -TestsOnly  # just the engine test runner
```

`build.ps1` finds Visual Studio via `vswhere` (or the default Build Tools path) and uses
the CMake and Ninja that ship with it, so nothing has to be on `PATH`.

App: `build\LoopMind_artefacts\Release\LoopMind.exe`

**ASIO:** nothing to download. JUCE bundles the Steinberg ASIO SDK headers, and
the Windows build sets `JUCE_ASIO=1`. See the licensing section for its terms.

### macOS / Linux

```bash
./build.sh              # needs cmake (and ninja, optional)
./build.sh --clean --skip-tests
```

Linux packages (Debian/Ubuntu): `build-essential cmake ninja-build libasound2-dev
libjack-jackd2-dev libfreetype-dev libfontconfig1-dev libx11-dev libxrandr-dev
libxinerama-dev libxcursor-dev libxext-dev libgl1-mesa-dev`.

### Tests

`ctest` runs `LoopMindTests` once per test case (also runnable directly, e.g.
`LoopMindTests MidiLearnCC`). The tests drive the engine with simulated audio callbacks
of many block sizes and a sample-index ramp as input, so every recorded sample proves
exactly when it arrived. Every `process()` call runs under a counting global
`operator new`/`delete` guard that must stay at zero.

| Test | What it proves |
|---|---|
| RecordLengthFreeMode | first loop length = press-to-press samples, tempo derived; later loops snap to multiples (round down / extend), block sizes 32–1000 |
| RecordLengthTempoMode | quantized start on the bar, lengths in whole bars (incl. non-integer bar lengths), count-in |
| QuantizedStartAcrossBlocks | bar / beat / loop boundaries falling inside irregular blocks start on the exact sample |
| OverdubSumWraparound | overdub sums into the loop and wraps at the loop end, with and without latency |
| UndoRedoLayer | partial layer (region swap), full layer (pointer swap), undo while overdubbing |
| SceneLaunch | scene launch on the grid stops other clips on those tracks only; sample-accurate playback |
| LatencyCompensation | recordings shifted by input + output latency + calibration |
| InputFxHook | dry recording, independent live and replay FX, scene stacks and recorded effect changes |
| MidiLearnCC | learned CC fires at the exact sample; momentary vs toggle detection; toggle = one stomp per action; continuous pedal smoothing; toe switch; direct track cycle; wizard exclusions; FBV defaults |
| FbvPerformance | sample-accurate holds, independent LOOP and FX mappings, tuner input and monitor mute, mapping migration |
| NoAllocationInCallback | guard self-check + 600-step randomised session |
| Metronome | sample-accurate beat patterns and subdivisions, sparse multi-output routing, level smoothing, count-in |
| MixerRouting | input trim, hardware and nested bus routing, sends, output faders, metering and no callback allocations |
| MixerFxStack | zero-latency effect stacks, bypass, mix, live edits and allocation-free processing |
| TunerPitch | bass and guitar pitch with overtones, silence and unpitched noise |
| ProjectRoundTrip | project folder (JSON + 32-bit float WAV) and settings round trip |
| AudioDeviceSetup | simulated duplex interface, full input selection, small buffers and driver fallback |

## Run / first setup

### Your first loop

1. Click **Start Click**. On a learned FBV Shortboard in **LOOP** mode, press **REVERB**.
2. Click an empty cell or **Record Loop** for the selected cell. On the FBV, press **A** for the first track. Add tracks as you need them, then use **B**, **C** or **D** for tracks 2–4. New projects start with one track in Tempo mode and queue recording for the next bar when the click is already running.
3. Near the end of the last bar, click **Finish Loop** or press the same FBV switch again. The loop closes to the nearest whole bar and starts playing.

Use the arrow below **4/4** for recording presets. For a count-in, choose **4/4 with One-Bar Count-In**, leave the transport stopped, and go straight to **Record Loop** or your FBV track switch. **Free Loop** lets the first take set the tempo and length.

### Audio setup

1. In **Audio Settings**, use the named interface button when input and output are
   split, or **Use low-latency audio**. This pairs the interface and enables all
   supported inputs. Select a driver manually when needed, such as ASIO on Windows.
   The panel shows the driver-reported round trip and the recording shift.
2. **Monitoring**: software monitoring is **on** by default, so your guitar (Hi-Z
   instrument input) is heard through the track's input FX chain. Turn **Direct Monitor
   off in Focusrite Control**, otherwise you hear the dry signal as well.
3. Every track records input 1 by default. Pick a mono input or stereo pair in the
   track header or Mixer. The Mixer shows the input device and opens Audio Settings
   from **Audio Inputs**.
4. **Calibration offset**: if overdubs land slightly early or late against what you
   heard, nudge the calibration (ms) in Settings. Positive shifts recordings earlier.

The low-latency profile tries a 16-frame buffer when the driver offers it, with
32 and 64 as fallbacks. A session with recorded clips keeps its sample rate. Raise
the buffer if live monitoring crackles.

### FBV Shortboard MkII setup (MIDI learn)

Plug the Shortboard MkII in over USB. In Line 6 **FBV Control**, use CC momentary
(127 on press, 0 on release) for switches you want to hold. CC toggle (127 and 0
on alternate stomps) works for press actions.

1. Open **MIDI / FBV**. LoopMind enables all MIDI inputs on first run. You can
   also enable the FBV in **Audio / Settings**.
2. On the **FBV Shortboard MkII** tab, choose **Run setup wizard**. Tap each
   switch when prompted, then move the expression pedal in both toe-switch
   positions. Use **Skip** for unused controls and **Back** to redo a step. The
   wizard detects toggle switches and shows which assignments lose their hold
   action.
3. **FUNCTION 2** switches between LOOP and FX while audio continues. A press
   fires immediately and a momentary switch's hold action fires after 600 ms.
   Use the LOOP and FX buttons in the learn panel to edit each mode. The learned
   physical control is shared across both modes.

| Control | LOOP | FX |
|---|---|---|
| A, B, C, D | Rec/play/overdub tracks 1–4. Hold to clear the targeted slot. | Recall Clean, Crunch, Lead or Ambient. |
| BANK ▲ / ▼ | Previous / next scene | Previous / next preset bank |
| FUNCTION 1 | Undo. Hold for redo. | Rec/play/overdub on selected track. Hold for undo. |
| FUNCTION 2 | Switch to FX. Hold to open or close Board. | Switch to LOOP. Hold to open or close Board. |
| STOMP | Stop selected track | Drive on/off |
| MODULATION | Stop all | Chorus on/off |
| DELAY | Launch selected scene | Delay on/off |
| REVERB | Start or mute the click | Reverb on/off |
| TAP | Tap tempo. Hold to open the tuner. | Tap delay time. Hold to open the tuner. |
| Expression pedal | Selected track volume or overdub feedback | Wah or volume |
| Toe switch | Switch between volume and feedback | Switch between Wah and volume |

In FX mode, **STOMP**, **MODULATION**, **DELAY**, and **REVERB** toggle the first matching effect in the monitored track's stack. Preset banks, tap delay and the FX pedal controls are reserved for later. Use **Board** or **B** to see the physical layout, switch activity and pedal position and preview either mode.

Open **Tuner** from the toolbar or hold TAP. The tuner reads the monitored
input before effects and fades down live monitoring while the loops keep
playing. Press TAP once, **Esc**, or **Close Tuner** to exit.

MIDI learn and the footswitches use the audio device's timeline. LoopMind
rescans for the FBV every two seconds and reopens it after a replug or sleep.

### Using the grid

- Click a cell = the one-switch cycle: empty → record → play → overdub → play …
- Right-click a cell: clear, duplicate, halve / double length, rename, export WAV,
  import audio. Drag a clip to move it, **Alt**-drag to copy. Drop WAV/AIFF/FLAC/OGG
  files from the OS onto a cell to import (several files fill the following scenes).
- Click a scene header to launch the scene; right-click to rename.
- The white outline marks the selected slot for the footswitch and keyboard. Each explicit record action targets its cell directly.
- Tempo mode records whole bars. In Free mode, the first loop sets the master length
  and the tempo, and later loops snap to multiples of the master.

### Mixer and effects

Open **Mixer** (X) to choose each track's input, trim, output or group bus, and post-fader send. The track and mixer input menus group mono, stereo, and S/PDIF choices by the interface's channel names. Group buses sum tracks and can feed another bus or a hardware output pair. Output strips and the master control the hardware mix. The click keeps its own destinations.

Click **FX** on a track to open its stack. **Live FX** in the mixer controls what you hear while playing. **Replay FX** on the track controls how its raw loops play. Each scene shares the track stack until you give that scene its own stack.

Enable **Capture FX changes** before a new take to save moves such as bypass switches and wah sweeps with that loop. The raw audio is saved separately. **Replay captured moves** switches between those moves and the current scene stack. In the FBV's FX mode, the expression pedal sweeps a Wah in the current live stack.

Select a track, group bus, or output to edit its serial FX stack. Use **Edit FX Stack** on the performance screen to jump to the selected track. Add, reorder, bypass, and adjust each effect and its wet/dry mix. Track, bus, output settings, and their FX stacks save with the project.

Overdub layers share their stack's playback level. Stacks feeding the same hardware mix share its loop playback level, while their faders set the relative balance. The click and live input monitor retain separate levels.

### Click and count-in

Click the time signature in the transport to choose the accent pattern, click sound, and subdivisions.
Count-in uses the click even when the regular click is disabled. Send it to up to four mono or stereo
destinations with separate levels. Scarlett 18i20 defaults to outputs 7/8, Scarlett 8i8 to 3/4, and other
devices to 1/2 when available. Use **Audio / Settings** to enable the outputs you want to send to.

### Keyboard shortcuts (mirror the footswitch actions)

| Key | Action |
|---|---|
| Space | rec / play / overdub on the selected slot |
| 1–8 | rec / play / overdub on track N (selected scene) |
| S | stop selected track |
| Esc | close the tuner or board if open. Otherwise stop all. |
| Ctrl+Z / Ctrl+Y (Ctrl+Shift+Z) | undo / redo layer |
| ↑ ↓ | previous / next track |
| ← → | previous / next scene |
| Enter | launch selected scene |
| B | show / hide the FBV board |
| M | start or mute the click |
| T | tap tempo |
| E | expression pedal target (volume / feedback) |
| P | transport play / stop |
| X or F9 | open the mixer |
| Delete | clear selected slot |
| Ctrl+S / Ctrl+Shift+S / Ctrl+O / Ctrl+N | save / save as / open / new project |

## Files

- Project = folder: `project.loopmind` (JSON) + `audio/*.wav` (32-bit float).
- Settings (audio device, click destinations, MIDI mappings and inputs, calibration):
  `%APPDATA%\LoopMind\settings.json` (Windows), `~/Library/Application Support/LoopMind/settings.json`
  (macOS), `~/.config/LoopMind/settings.json` (Linux).

## Source layout

```
src/engine   real-time engine: Engine (clips, tracks, transport, scenes, undo),
             Command FIFO, ClipBuffer, TempoGrid, Metronome, LatencyCompensation,
             InputProcessor (FX hook) - no GUI dependencies
src/midi     MidiAction / MidiMapping (learn, trigger modes, continuous targets),
             FbvShortboard (board layout + default looper mapping), MidiInputRouter
             (device routing + 2 s hot-plug rescan)
src/model    Project (JSON + WAV save/load, import/export), AppSettings
src/ui       MainComponent, GridComponent, TrackHeader, TransportBar, SettingsPanel,
             MidiLearnPanel (board view + wizard + action list), look and feel
tests/       offline engine/model tests + allocation guard
```

No GitHub Actions workflows: build and test locally.

### App icons

The MindSuite LM mark in `assets/logo.svg` supplies the in-app logo and every platform icon.
Regenerate and check the icon set with the tools in the sibling MindSuite checkout.

```sh
node ../MindSuite/tools/make-app-icons.mjs --svg assets/logo.svg --out assets/icons
node ../MindSuite/tools/check-icons.mjs --root .
```

## Licences

[LoopMind copyright](COPYRIGHT.txt) and the third-party notices are accessible
from **About LoopMind**. The `ThirdPartyNotices.txt` file ships in
`LoopMind.app/Contents/Resources/Licenses` on macOS and in the `Licenses`
folder beside the executable on Windows and Linux.

JUCE 8 is available under AGPLv3 or the commercial JUCE licence. Steinberg's
ASIO SDK is available under GPLv3 or a separate proprietary Steinberg licence.
Before distributing LoopMind, establish the applicable JUCE and ASIO rights
and satisfy their distribution terms.
