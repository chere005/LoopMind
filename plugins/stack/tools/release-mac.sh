#!/bin/sh
# Cut a LoopMind Stack macOS release LOCALLY on the Mac: build the plugin alone, run its tests,
# Developer ID signing with the hardened runtime, notarization + stapling, the zip
# LoopMind-Stack_<v>_macOS_<arch>.zip (AU + VST3 + Install.txt) and SHA256SUMS-macos.txt.
# Its own version (plugins/stack/CMakeLists.txt), notes (plugins/stack/docs/releases/<v>.md) and
# tag (stack-v<v>); the app is neither built nor bumped. Uploads NOTHING: it prints the gh commands.
#
#   sh plugins/stack/tools/release-mac.sh <version> [--identity "Developer ID Application: NAME (TEAMID)"]
#                                         [--notary-profile PROFILE] [--notes-file FILE]
#                                         [--skip-build] [--skip-checks] [--checks-dir DIR] [--dry-run]
#
#   --identity        codesign identity (default: $LOOPMIND_SIGN_IDENTITY)
#   --notary-profile  `xcrun notarytool store-credentials` profile (default: $LOOPMIND_NOTARY_PROFILE)
#   --dry-run         build, test and package unsigned into dist/<v>-dry-run: no signing, no notarization
#   LOOPMIND_CMAKE_ARGS   extra cmake configure arguments (toolchain, JUCE source dir, ...)
#
# Output (plugins/stack/dist/ is git-ignored): dist/<v>/LoopMind-Stack_<v>_macOS_<arch>.zip, SHA256SUMS-macos.txt.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN_DIR=$(cd "$HERE/.." && pwd)
ROOT=$(cd "$PLUGIN_DIR/../.." && pwd)

PLUGIN_SLUG=stack
PLUGIN_NAME="LoopMind Stack"
PLUGIN_TARGET=LoopMindStack
PLUGIN_ASSET=LoopMind-Stack
PLUGIN_TESTS='^StackPlugin$'

plugin_install_text() {
  cat <<TXT
LoopMind Stack $VERSION (AU + VST3, Apple Silicon and Intel)

Copy "LoopMind Stack.component" to ~/Library/Audio/Plug-Ins/Components
and "LoopMind Stack.vst3" to ~/Library/Audio/Plug-Ins/VST3, then restart your DAW.

Setup: Live on the guitar track, Loop on each loop track (or one on a summing stack),
Bus on the stereo out. Instances in the same group share one setting.
TXT
}

. "$ROOT/tools/release/plugin-release-common.sh"
plugin_release_mac "$@"
