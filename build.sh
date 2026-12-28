#!/usr/bin/env bash
# LoopMind - macOS / Linux build script.
# Configures with CMake (Ninja if available), builds Release and runs the engine tests.
#
#   ./build.sh               configure (first run downloads JUCE), build, test
#   ./build.sh --clean       wipe build/ first
#   ./build.sh --skip-tests
#   ./build.sh --tests-only  build only the offline test runner
#   CONFIG=Debug ./build.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
BUILD="$ROOT/build"
CONFIG="${CONFIG:-Release}"
CLEAN=0; SKIP_TESTS=0; APP=ON

for arg in "$@"; do
  case "$arg" in
    --clean) CLEAN=1 ;;
    --skip-tests) SKIP_TESTS=1 ;;
    --tests-only) APP=OFF ;;
    *) echo "unknown option: $arg" >&2; exit 2 ;;
  esac
done

[ "$CLEAN" = 1 ] && rm -rf "$BUILD"

GEN=()
if command -v ninja >/dev/null 2>&1; then GEN=(-G Ninja); fi

cmake -S "$ROOT" -B "$BUILD" ${GEN[@]+"${GEN[@]}"} -DCMAKE_BUILD_TYPE="$CONFIG" -DLOOPMIND_BUILD_APP="$APP"
cmake --build "$BUILD" --config "$CONFIG" --parallel

if [ "$SKIP_TESTS" = 0 ]; then
  ctest --test-dir "$BUILD" --output-on-failure -C "$CONFIG"
  grep -h '^SKIPPED ' "$BUILD/Testing/Temporary/LastTest.log" || true   # why a timing test was skipped
fi

if [ "$(uname)" = "Darwin" ]; then
  echo "App: $BUILD/LoopMind_artefacts/$CONFIG/LoopMind.app"
else
  echo "App: $BUILD/LoopMind_artefacts/$CONFIG/LoopMind"
fi
