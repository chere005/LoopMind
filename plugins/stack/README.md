# LoopMind Stack

Just the auto gain adjuster for multiple tracks from LoopMind; gives me LoopMind-like behavior in other DAWs that I already used.

AU (macOS) and VST3 (macOS, Windows) effect plugin for your DAW. It does what LoopMind does in its
own mixer: headroom on the loops, a lift on the live guitar, and a soft limiter on the output, with
one setting shared by every Stack in the project.

Its own project: own version (`project(LoopMindStack VERSION ...)` in `CMakeLists.txt`), release
notes in `docs/releases/`, tag `stack-v<version>`, own GitHub release. It does not build or bump the
LoopMind app.

## Use

- **Setup:** role **Live** on the guitar track, **Loop** on each loop track (or one on a summing
  stack), **Bus** on the stereo out.
- **Groups:** instances with the same group number (1 to 8) share one setting (loops trim, live
  trim, bus trim, limiter, ceiling). Linking needs every instance loaded in one host process.
- Install by copying: macOS `~/Library/Audio/Plug-Ins/Components` (AU) and
  `~/Library/Audio/Plug-Ins/VST3`; Windows `%LOCALAPPDATA%\Programs\Common\VST3` or
  `%COMMONPROGRAMFILES%\VST3`.

## Build

Needs CMake 3.22+ and a C++20 compiler (Xcode on macOS, Visual Studio 2022 on Windows). JUCE is
downloaded on first configure (`-DFETCHCONTENT_SOURCE_DIR_JUCE=<path>` uses a local copy).

```
cmake -S plugins/stack -B plugins/stack/build
cmake --build plugins/stack/build
```

Bundles land in `plugins/stack/build/LoopMindStack_artefacts/Release/{AU,VST3}`. It links the
repository's shared library (`cmake/LoopMindShared.cmake`: soft limiter, effect chain, FBV
mapping). Beside the app, the top-level build also builds it (`-DLOOPMIND_BUILD_STACK=OFF` skips).

## Tests

`StackPlugin` (group registry, DSP, saved state) is part of `LoopMindTests`
(`tests/StackTests.cpp`): `ctest -R StackPlugin` in a top-level build.

## Release

```
sh plugins/stack/tools/release-mac.sh <version> --identity "..." --notary-profile <profile> [--dry-run]
.\plugins\stack\tools\release-win.ps1 -Version <version>
```

Write `docs/releases/<version>.md` and bump the version in `CMakeLists.txt` first. The scripts
print the `gh release create stack-v<version>` commands and upload nothing.
