#!/bin/sh
# Cut a LoopMind Pedalboard macOS release LOCALLY on the Mac: build the plugin alone, run its tests,
# Developer ID signing with the hardened runtime, notarization + stapling, the zip
# LoopMind-Pedalboard_<v>_macOS_<arch>.zip (AU + VST3 + Install.txt) and SHA256SUMS-macos.txt.
# Its own version (plugins/pedalboard/CMakeLists.txt), notes (plugins/pedalboard/docs/releases/<v>.md) and
# tag (pedalboard-v<v>); the app is neither built nor bumped. Uploads NOTHING: it prints the gh commands.
#
#   sh plugins/pedalboard/tools/release-mac.sh <version> [--identity "Developer ID Application: NAME (TEAMID)"]
#                                         [--notary-profile PROFILE] [--notes-file FILE]
#                                         [--skip-build] [--skip-checks] [--checks-dir DIR] [--dry-run]
#
#   --identity        codesign identity (default: $LOOPMIND_SIGN_IDENTITY)
#   --notary-profile  `xcrun notarytool store-credentials` profile (default: $LOOPMIND_NOTARY_PROFILE)
#   --dry-run         build, test and package unsigned into dist/<v>-dry-run: no signing, no notarization
#   LOOPMIND_CMAKE_ARGS   extra cmake configure arguments (toolchain, JUCE source dir, ...)
#
# Output (plugins/pedalboard/dist/ is git-ignored): dist/<v>/LoopMind-Pedalboard_<v>_macOS_<arch>.zip, SHA256SUMS-macos.txt.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN_DIR=$(cd "$HERE/.." && pwd)
ROOT=$(cd "$PLUGIN_DIR/../.." && pwd)

PLUGIN_SLUG=pedalboard
PLUGIN_NAME="LoopMind Pedalboard"
PLUGIN_TARGET=LoopMindPedalboard
PLUGIN_ASSET=LoopMind-Pedalboard
PLUGIN_TESTS='^Pedalboard(Mapping|Presets|Live|FbvPort|Realtime|Fx)$|^(InputFxClicks|MixerFxStack)$'

plugin_install_text() {
  cat <<TXT
LoopMind Pedalboard $VERSION (AU + VST3, Apple Silicon and Intel)

Copy "LoopMind Pedalboard.component" to ~/Library/Audio/Plug-Ins/Components
and "LoopMind Pedalboard.vst3" to ~/Library/Audio/Plug-Ins/VST3, then restart your DAW.

Setup: put it on the guitar track (an effect; in Logic it is a MIDI-controlled effect). It listens to
the FBV itself, so it answers whichever track is selected; instances in one project link and the live
one answers the board. Choose your own NAM capture in its window: none is bundled.
TXT
}

. "$ROOT/tools/release/plugin-release-common.sh"
plugin_release_mac "$@"
