# LoopMind

A low-latency looper DAW for playing live: record and overdub loops in real time, with your
hands on the guitar and your feet on a MIDI foot controller.

![Loops, Multitrack and the footswitch board](docs/images/loops-multitrack.png)

| Pedalboard | Mixer |
|---|---|
| ![Pedalboard view](docs/images/pedalboard.png) | ![Mixer](docs/images/mixer.png) |

- **Loops**: a grid of tracks and scenes. A scene's first loop sets its length and tempo; later takes stay phase-locked to it.
- **Multitrack**: a 16-track timeline for takes, loops dragged in, imported audio and stem splitting.
- **Input FX**: one fixed 16-slot guitar chain (amp, cab, drives, modulation, delay, reverb) recorded into each loop.
- **Boards**: Line 6 FBV Shortboard MkII and Behringer FCB1010 maps built in; MIDI learn for everything else.
- **Instruments and plugins**: 28 built-in sounds, plus your own VST3 and AU effects and instruments.

**Download:** [releases](https://github.com/chere005/LoopMind/releases) (Windows installer, macOS app; both update themselves).
**Using it:** [the manual](docs/MANUAL.md).

## Build

C++20, CMake 3.22+, JUCE 8.0.17 (pinned, fetched on the first configure). One script configures, builds Release and runs the tests.

Windows (Visual Studio 2022 or Build Tools; no admin, nothing on `PATH`):

```powershell
.\build.ps1             # -Clean, -SkipTests, -TestsOnly, -Config Debug
```

macOS / Linux (needs `cmake`; `ninja` optional):

```bash
./build.sh              # --clean, --skip-tests, --tests-only
```

The app lands in `build/LoopMind_artefacts/Release/`.

- **Audio:** ASIO with WASAPI fallback on Windows (the ASIO headers ship with JUCE), CoreAudio on macOS, ALSA and JACK on Linux.
- **Linux packages (Debian/Ubuntu):** `build-essential cmake ninja-build libasound2-dev libjack-jackd2-dev libfreetype-dev libfontconfig1-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxext-dev libgl1-mesa-dev`
- **CMake options** (all `ON`; stems only on macOS and Windows x64): `LOOPMIND_BUILD_APP`, `LOOPMIND_BUILD_TESTS`, `LOOPMIND_BUILD_STACK`, `LOOPMIND_BUILD_PEDALBOARD`, `LOOPMIND_STEMS`, `LOOPMIND_BUILD_RENDER`, `LOOPMIND_BUILD_UPDATE_TOOL`.

## Test

`ctest --test-dir build` runs every case; `LoopMindTests <Case>` runs one. The tests drive the
engine offline with simulated audio callbacks, so timing is checked to the sample, and every
`process()` call runs under an allocation guard that must stay at zero.
[What each test proves](docs/TESTS.md).

`LoopMind --snapshot out.png [--panel pedalboard|mixer|song-demo] [--compact|--wide]` renders a
view to a PNG without opening a window. The screenshots above are made this way.

## Source layout

| Path | What is in it |
|---|---|
| `src/engine` | Real-time engine: clips, tracks, scenes, transport, undo, FX chain, metronome, latency compensation. No GUI dependencies. |
| `src/audio` | Device setup, reconnecting a lost interface, sample-rate conversion of clips. |
| `src/midi` | MIDI learn and actions, the built-in FBV and FCB1010 maps, device routing and hot-plug. |
| `src/instruments` | Built-in instruments and keyboard layouts. |
| `src/plugins` | VST3 / AU hosting, out-of-process scanning, blacklist. |
| `src/model` | Project (JSON + 32-bit float WAV), settings, presets. |
| `src/ui` | The JUCE interface: grid, timeline, mixer, pedalboard, keys. |
| `src/stems` | Stem splitting (Demucs). |
| `src/update` | Self-updater: signed feed, download, verify, swap. |
| `plugins/stack`, `plugins/pedalboard` | Two AU / VST3 plugins. Each is its own CMake project with its own version, tags and README. |
| `cmake` | JUCE fetch, and the shared library the app and plugins link. |
| `tests` | Offline engine and model tests. |
| `tools` | Release scripts, update signing, FBV presets, tone renders. |
| `installer` | NSIS installer (Windows), entitlements (macOS). |
| `third_party` | Monocypher (Ed25519, SHA-512). |

Rules the code keeps:

- The audio callback never allocates, locks, logs or does I/O. The UI talks to it through a command FIFO and reads snapshots.
- Switching between LOOPER and PEDALBOARD keeps all thirteen footswitch tiles in place (`PedalboardLayout`).
- No GitHub Actions: build, test and release locally. See [releasing](docs/RELEASING.md).

Icons come from `assets/logo.svg`, using the tools in a sibling MindSuite checkout:

```sh
node ../MindSuite/tools/make-app-icons.mjs --svg assets/logo.svg --out assets/icons
node ../MindSuite/tools/check-icons.mjs --root .
```

## Design notes

[Design](docs/DESIGN.md) · [FX chain](docs/FX_DESIGN.md) · [Input FX](docs/INPUT-FX.md) ·
[Multitrack](docs/SONG-TRACKS.md) · [UI](docs/UI_PHASE.md) · [Releasing](docs/RELEASING.md)

## Licence

AGPL-3.0-only; see [LICENSE](LICENSE). Built on JUCE 8 (AGPLv3 option) and, on Windows, the
Steinberg ASIO SDK (GPLv3 option). The bundled cabinets are AK-SPKRS by Adventure Kid (CC BY 4.0)
and the Concert Grand is adapted from Salamander Grand Piano v3 (CC BY 3.0).
[Full credits](docs/MANUAL.md#licences-and-credits).
