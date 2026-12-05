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

**ASIO:** nothing to download. JUCE 8.0.11+ bundles the Steinberg ASIO SDK headers,
which Steinberg relicensed under GPLv3 in 2025; the build sets `JUCE_ASIO=1`.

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
| InputFxHook | Print FX on/off, chain latency compensation, RT-safe chain swap |
| MidiLearnCC | learned CC fires at the exact sample; momentary vs toggle detection; toggle = one stomp per action; continuous pedal smoothing; toe switch; direct track cycle; wizard exclusions; FBV defaults |
| NoAllocationInCallback | guard self-check + 600-step randomised session |
| Metronome | clicks exactly on beats, accented downbeat |
| ProjectRoundTrip | project folder (JSON + 32-bit float WAV) and settings round trip |

## Run / first setup

1. **Audio / Settings**: pick the device type (ASIO for a Focusrite), device, a
   64–128 sample buffer, and enable the input channels you use. The panel shows the
   device-reported round-trip latency and the record shift actually applied.
2. **Monitoring**: software monitoring is **on** by default, so your guitar (Hi-Z
   instrument input) is heard through the track's input FX chain. Turn **Direct Monitor
   off in Focusrite Control**, otherwise you hear the dry signal as well.
3. Every track records input 1 by default (one guitar, many loop tracks); change it in
   the track header (mono or stereo pair).
4. **Calibration offset**: if overdubs land slightly early or late against what you
   heard, nudge the calibration (ms) in Settings. Positive shifts recordings earlier.

### FBV Shortboard MkII setup (MIDI learn)

The Shortboard MkII is USB class compliant: plug it in, no driver. It sends on MIDI
channel 1 by default; its switches are configured in Line 6 **FBV Control** as either
*CC momentary* (127 on press, 0 on release) or *CC toggle* (127/0 alternately).
LoopMind handles both and works out which one each switch is.

1. Open **MIDI / FBV**. LoopMind enables all MIDI inputs on first run (otherwise tick
   the FBV in Audio / Settings). The transport bar shows `FBV: connected`.
2. On the **FBV Shortboard MkII** tab click **Run setup wizard**, then press each
   control when asked ("Press BANK ▲", "Press A", ..., "Rock the expression pedal",
   "Press the toe switch"). Use **Skip** for controls you don't want and **Back** to
   redo one. A short tap is enough: if a release follows within ~400 ms the switch is
   *momentary*, if not it is a *toggle* (every message counts as one press, so toggles
   never need two stomps).
3. The wizard then applies the looper layout:

   | Control | Action |
   |---|---|
   | A, B, C, D | rec / play / overdub on tracks 1–4 in the selected scene |
   | BANK ▲ / BANK ▼ | previous / next scene |
   | FUNCTION 1 / FUNCTION 2 | undo / redo layer |
   | STOMP | stop selected track |
   | MODULATION | stop all |
   | DELAY | launch selected scene |
   | REVERB | metronome on/off |
   | TAP | tap tempo (a hold on the board is its tuner) |
   | Expression pedal | selected track volume |
   | Toe switch | flips the pedal between track volume and overdub feedback |

4. Any slot can be re-learned (**Learn**), reassigned (action list) or switched between
   momentary/toggle. The **All actions** tab maps any action or continuous target
   (track volume, master volume, overdub feedback, metronome level) to any controller.
   Mappings are saved automatically.

MIDI learn and the footswitches run on the audio thread's timeline, so the audio
device must be running. If the FBV drops out after sleep or a replug, LoopMind rescans
every 2 s and reopens it automatically. LoopMind never changes the board's LEDs or
display.

### Using the grid

- Click a cell = the one-switch cycle: empty → record → play → overdub → play …
- Right-click a cell: clear, duplicate, halve / double length, rename, export WAV,
  import audio. Drag a clip to move it, **Alt**-drag to copy. Drop WAV/AIFF/FLAC/OGG
  files from the OS onto a cell to import (several files fill the following scenes).
- Click a scene header to launch the scene; right-click to rename.
- The yellow outline is the selected slot: what the feet (and keyboard) target.
- Free mode (default): the first loop sets the master length and the tempo (auto or a
  chosen bar count); later loops snap to multiples. Tempo mode: loops are whole bars.

### Keyboard shortcuts (mirror the footswitch actions)

| Key | Action |
|---|---|
| Space | rec / play / overdub on the selected slot |
| 1–8 | rec / play / overdub on track N (selected scene) |
| S | stop selected track |
| Esc | stop all |
| Ctrl+Z / Ctrl+Y (Ctrl+Shift+Z) | undo / redo layer |
| ↑ ↓ | previous / next track |
| ← → | previous / next scene |
| Enter | launch selected scene |
| M | metronome on/off |
| T | tap tempo |
| E | expression pedal target (volume / feedback) |
| P | transport play / stop |
| Delete | clear selected slot |
| Ctrl+S / Ctrl+Shift+S / Ctrl+O / Ctrl+N | save / save as / open / new project |

## Files

- Project = folder: `project.loopmind` (JSON) + `audio/*.wav` (32-bit float).
- Settings (audio device, MIDI mappings and inputs, calibration):
  `%APPDATA%\LoopMind\settings.json` (Windows), `~/Library/LoopMind/settings.json`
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

## Licences

JUCE 8 is dual-licensed (AGPLv3 or commercial) and the bundled Steinberg ASIO SDK is
GPLv3, so a distributed Windows build with ASIO must use GPL-compatible terms (or a
JUCE commercial licence plus a separate Steinberg ASIO licence).
