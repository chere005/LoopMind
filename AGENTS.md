<!-- AgentSuite:reference:begin -->
Read and follow the shared baseline at `~/GIT/AgentSuite/AGENTS.md` before working here.
If the checkout is elsewhere, locate `AgentSuite/AGENTS.md` beside this repository's main checkout.
The shared `dtp` and `tdtp` definitions, authorization, and installed result apply in every project and worktree; local lane details do not redefine them.
@~/GIT/AgentSuite/AGENTS.md
<!-- AgentSuite:reference:end -->

- LoopMind is a C++20 / JUCE 8 live looper and multitrack app for macOS, Windows and Linux; `plugins/stack` and `plugins/pedalboard` are separate AU / VST3 products with their own CMake project, version, notes and tags (`stack-vX.Y.Z`, `pedalboard-vX.Y.Z`).
- Build and test with `./build.sh` (macOS, Linux) or `.\build.ps1` (Windows); `./build.sh --tests-only` skips the app. The first configure downloads JUCE and Eigen at pinned hashes (`cmake/LoopMindJuce.cmake`, `CMakeLists.txt`).
- Run one case with `LoopMindTests <Case>`; `ctest --test-dir build` runs them all. With the app built, ctest also renders panels through `LoopMind --snapshot out.png`, which opens no window.
- Anything `Engine::process()` reaches must not allocate, lock, log or do I/O: the tests run it under an allocation guard. The UI sends a `Command` (`src/engine/Command.h`) through the FIFO and reads atomics or snapshots.
- `src/engine`, `src/midi`, `src/model` and `src/instruments` compile into the offline tests without a GUI; keep JUCE GUI code in `src/ui`.
- Source lists in `CMakeLists.txt` are explicit. A new test needs its file in the `LoopMindTests` sources and its name in `LOOPMIND_TEST_NAMES` (`LOOPMIND_TIMING_TESTS` if it judges processor time), or ctest never runs it; describe it in `docs/TESTS.md`.
- Code the app and the plugins share is listed in `cmake/LoopMindShared.cmake`; a change there changes all three products.
- Saved files depend on ids and order: append new `Action`, `FxType`, effect parameter and pane values, never reorder or rename their ids. Older projects open through `src/model/ProjectMigration`; `tests/data/v4-project` is a fixture of one.
- Wrap every non-ASCII string literal in `src` in `juce::String::fromUTF8` or `juce::CharPointer_UTF8`; the `SourceText` test fails otherwise.
- The interface is always dark. `Palette` in `src/ui/LoopMindLookAndFeel.h` must match the dark values in `palette/palette.json`: `cmake -P tests/Palette.cmake` checks it without a build.
- `PedalboardLayout` keeps the thirteen switch tiles in the same place in LOOPER and PEDALBOARD.
- `cmake/patch-juce.cmake` fixes a CoreMIDI crash in the pinned JUCE; recheck it when the JUCE version changes.
- Releases follow `docs/RELEASING.md`: the version is the `project(LoopMind VERSION ...)` line, notes go in `docs/releases/<version>.md`, app tags are `vX.Y.Z`, and `latest.json` is uploaded last. The scripts print the `gh` commands and upload nothing.
- Change `src/update/UpdateKey.h` only by the rotation steps in `docs/RELEASING.md`: installed copies trust only the key they were built with.
- Do not add a GitHub Actions workflow.
