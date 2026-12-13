# LoopMind Pedalboard

Just the pedalboard from LoopMind; available as a plugin which takes native control over MIDI devices.

AU (macOS) and VST3 (macOS, Windows) effect plugin: the LoopMind PEDALBOARD as a plugin for Logic
and other DAWs. It runs the app's guitar chain (amp, cab, your own NAM capture, the 16 effects), the
thirteen footswitches and the expression pedal of the FBV Shortboard MkII as the app's PEDALBOARD
drives them, with the same screen. There is no looping, no tracks and no recording: it is the effect
chain and the board.

Its own project: own version (`project(LoopMindPedalboard VERSION ...)` in `CMakeLists.txt`), release
notes in `docs/releases/`, tag `pedalboard-v<version>`, own GitHub release. It does not build or bump
the LoopMind app.

## Why a plugin

A DAW's controller assignments stick to one track and one plugin slot, and break when the FX stack
changes. Here the footswitch -> effect assignments live inside the plugin, by effect id (`drive1`,
`delay`, `pedalGain`...), never as host parameters, so reordering or adding plugins around it keeps them.

## Use

- **Put it on the guitar track** as an effect (in Logic it is a MIDI-controlled effect, so it also
  receives the track's MIDI). Stereo in / out; a mono input plays through both sides.
- **The board.** Click a switch to switch its effect; its name badge chooses what it does (any of the
  16 effects, a pedal target GAIN / WHAMMY / DLY TIME, or a preset); EDIT (or right-click) opens the
  effect's settings; effects on no switch sit in the RACK strip. The pedal drags with the mouse; its
  label flips WAH / VOL. Defaults are the app's PEDALBOARD layout.
- **Holds (FBV).** As in the app's PEDALBOARD: hold STOMP, MODULATION, DELAY or REVERB for 600 ms to
  recall preset 1-4 of the current page (four presets a page; the tiles name them, "hold: Clean", and
  the one holding the current preset reads "hold: ▶ Clean" on a gold mark; the display names the
  preset in gold with its switch); hold BANK up / down to step to the
  next / previous preset. The hold fires while the switch is still down. On these six switches a tap
  switches the effect on the release, and a hold never switches it. A-D have no hold and switch on
  the press. A latching (toggle) mapping has no holds and switches on the press; a click on the
  screen always switches at once.
- **FBV, directly (macOS).** The plugin opens the FBV's MIDI port itself (CoreMIDI shares ports), so it
  answers whichever track is selected. "Listen to the FBV directly" is on by default on macOS and off on
  Windows, where a MIDI port is exclusive: there the FBV's MIDI reaches the plugin through the DAW. Host
  MIDI always works (the LoopMind FBV profile: CC 20-36 on channel 1, or LoopMind's learned mapping:
  FBV mapping > Use LoopMind's learned FBV mapping).
- **Several instances.** Instances in one host process link like Stack's: exactly one is **LIVE** and
  answers the FBV's direct port; the others keep processing their own sound. A new instance goes live
  only when none is; the Live button, a click on one of its switches, or host MIDI from a board control
  arriving at it moves live to it; when the live one is closed the most recently live of the rest takes
  over. (A host that runs plugins in separate processes cannot link them.)
- **Presets.** The preset list is the app's (factory sounds, then the files in LoopMind's presets
  folder, `~/Library/Application Support/LoopMind/presets` or `%APPDATA%\LoopMind\presets`).
  *Import preset...* and *Export preset...* read and write the app's preset files, switch table
  included, so sounds move both ways. The plugin's host state is the same JSON plus one extra object.
- **NAM.** *NAM: ...* chooses your own Neural Amp Modeler `.nam` capture; none is ever bundled. The
  cabinet IRs are the app's bundled ones.
- **Host parameters.** Only Input gain and Output gain; the switch mapping is never a host parameter.

Install by copying: macOS `~/Library/Audio/Plug-Ins/Components` (AU) and `~/Library/Audio/Plug-Ins/VST3`;
Windows `%LOCALAPPDATA%\Programs\Common\VST3` or `%COMMONPROGRAMFILES%\VST3`.

## Build

Needs CMake 3.22+ and a C++20 compiler (Xcode on macOS, Visual Studio 2022 on Windows). JUCE is
downloaded on first configure (`-DFETCHCONTENT_SOURCE_DIR_JUCE=<path>` uses a local copy).

```
cmake -S plugins/pedalboard -B plugins/pedalboard/build
cmake --build plugins/pedalboard/build
```

Bundles land in `plugins/pedalboard/build/LoopMindPedalboard_artefacts/Release/{AU,VST3}`. It links the
repository's shared library (`cmake/LoopMindShared.cmake`: the effect chain DSP, presets, the FBV
mapping, the cabinet IRs). Beside the app, the top-level build also builds it
(`-DLOOPMIND_BUILD_PEDALBOARD=OFF` skips).

## Layout

- `src/PedalboardCore` the chain and what the FBV does to it (the PEDALBOARD's switch / pedal logic,
  no JUCE processor), `PedalboardChain` (effects with stable ids), `PedalboardState` (host state =
  the app's preset JSON + settings), `PedalboardLive` (the live-instance registry), `PedalboardFbvPort`
  (the direct FBV port), `PedalboardProcessor` / `PedalboardEditor` (JUCE glue and the screen, which
  shares its drawing with the app: `src/ui/PedalboardPaint.h`, `src/model/PedalboardLayout.h`).
- `tools/PedalboardHostCheck.cpp` an offline host: loads the built AU / VST3, renders, checks state and
  snapshots the editor to PNG (`LoopMindPedalboardHostCheck <plugins...> --png-dir <dir>`).

## Tests

`PedalboardMapping`, `PedalboardPresets`, `PedalboardLive` and `PedalboardRealtime` are part of
`LoopMindTests` (`tests/PedalboardPluginTests.cpp`): `ctest -R Pedalboard` in a top-level build.
On macOS check the Audio Unit with `auval -v aumf Lpbd Lpmd` after copying it to
`~/Library/Audio/Plug-Ins/Components`.

## Release

```
sh plugins/pedalboard/tools/release-mac.sh <version> --identity "..." --notary-profile <profile> [--dry-run]
.\plugins\pedalboard\tools\release-win.ps1 -Version <version>
```

Write `docs/releases/<version>.md` and bump the version in `CMakeLists.txt` first. The scripts print
the `gh release create pedalboard-v<version>` commands and upload nothing.
