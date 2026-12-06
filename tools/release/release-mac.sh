#!/bin/sh
# Cut a LoopMind macOS release LOCALLY on the Mac (no GitHub Actions): build + test, Developer ID
# signing with the hardened runtime, notarization + stapling, the update zip, and (when this Mac
# holds the update key) its minisign signature and latest.json entry. Uploads NOTHING: it prints
# the gh commands.
#
#   sh tools/release/release-mac.sh <version> [--identity "Developer ID Application: NAME (TEAMID)"]
#                                   [--notary-profile PROFILE] [--key FILE] [--notes-file FILE]
#                                   [--skip-build] [--no-fetch-feed]
#
#   --identity        codesign identity (default: $LOOPMIND_SIGN_IDENTITY)
#   --notary-profile  `xcrun notarytool store-credentials` profile (default: $LOOPMIND_NOTARY_PROFILE)
#   --key             update secret key (default: ~/.loopmind/update-key/loopmind-update.key). Without
#                     it the zip is left for the Windows machine: upload it, then run
#                     tools\release\sign-from-release.ps1 -Version <version> there.
#
# Output (dist/ is git-ignored): dist/<v>/LoopMind_<v>_<arch>.app.zip, SHA256SUMS-macos.txt and, with
# the key, .minisig + latest.json.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
REPO=chere005/LoopMind
FEED_TAG=LoopMind-updates
die() { echo "release-mac: $*" >&2; exit 1; }
say() { echo "release-mac: $*" >&2; }

[ $# -ge 1 ] || { sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
VERSION=$1; shift
IDENTITY=${LOOPMIND_SIGN_IDENTITY:-}
PROFILE=${LOOPMIND_NOTARY_PROFILE:-}
KEY="$HOME/.loopmind/update-key/loopmind-update.key"
NOTES=
SKIP_BUILD=0
FETCH=1
while [ $# -gt 0 ]; do
  case "$1" in
    --identity) IDENTITY=${2:?}; shift 2 ;;
    --notary-profile) PROFILE=${2:?}; shift 2 ;;
    --key) KEY=${2:?}; shift 2 ;;
    --notes-file) NOTES=${2:?}; shift 2 ;;
    --skip-build) SKIP_BUILD=1; shift ;;
    --no-fetch-feed) FETCH=0; shift ;;
    *) die "unknown option $1" ;;
  esac
done

printf '%s' "$VERSION" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' || die "not a plain version: $VERSION"
CURRENT=$(sed -n 's/^project(LoopMind VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")
[ "$CURRENT" = "$VERSION" ] || die "CMakeLists.txt says $CURRENT, not $VERSION (bump it on Windows with release-win.ps1 -Bump, commit, pull)"
[ -n "$IDENTITY" ] || die "no --identity / LOOPMIND_SIGN_IDENTITY (a Developer ID Application certificate)"
[ -n "$PROFILE" ] || die "no --notary-profile / LOOPMIND_NOTARY_PROFILE (xcrun notarytool store-credentials)"
case "$(uname -m)" in arm64) ARCH=aarch64 ;; x86_64) ARCH=x86_64 ;; *) die "unknown architecture $(uname -m)" ;; esac

OUT="$ROOT/dist/$VERSION"
mkdir -p "$OUT"
[ -n "$NOTES" ] || { [ -f "$ROOT/docs/releases/$VERSION.md" ] && NOTES="$ROOT/docs/releases/$VERSION.md" || { NOTES="$OUT/notes.md"; [ -f "$NOTES" ] || echo "LoopMind $VERSION" > "$NOTES"; }; }

# 1. build + every ctest suite
if [ "$SKIP_BUILD" = 0 ]; then
  (cd "$ROOT" && ./build.sh) || die "build or tests failed"
fi
APP=$(ls -d "$ROOT"/build/LoopMind_artefacts/Release/LoopMind.app 2>/dev/null || ls -d "$ROOT"/build/LoopMind_artefacts/LoopMind.app 2>/dev/null || true)
[ -n "$APP" ] && [ -d "$APP" ] || die "no LoopMind.app in build/LoopMind_artefacts"
BUILT=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$APP/Contents/Info.plist")
[ "$BUILT" = "$VERSION" ] || die "the built app is $BUILT, not $VERSION"

# 2. Developer ID + hardened runtime (+ the microphone entitlement the hardened runtime needs)
STAGE="$OUT/stage"
rm -rf "$STAGE"; mkdir -p "$STAGE"
ditto "$APP" "$STAGE/LoopMind.app"
codesign --force --deep --options runtime --timestamp \
  --entitlements "$ROOT/installer/macos/LoopMind.entitlements" --sign "$IDENTITY" "$STAGE/LoopMind.app"
codesign --verify --deep --strict "$STAGE/LoopMind.app"

# 3. notarize, staple, zip the stapled app (the update asset)
ZIP="$OUT/LoopMind_${VERSION}_$ARCH.app.zip"
ditto -c -k --keepParent "$STAGE/LoopMind.app" "$OUT/notarize.zip"
xcrun notarytool submit "$OUT/notarize.zip" --keychain-profile "$PROFILE" --wait
xcrun stapler staple "$STAGE/LoopMind.app"
spctl --assess --type execute --verbose=4 "$STAGE/LoopMind.app" 2>&1 | grep -q 'source=Notarized Developer ID' \
  || die "Gatekeeper does not see a notarized Developer ID app"
rm -f "$OUT/notarize.zip" "$ZIP"
ditto -c -k --keepParent "$STAGE/LoopMind.app" "$ZIP"
(cd "$OUT" && shasum -a 256 "$(basename "$ZIP")" > SHA256SUMS-macos.txt)
say "built $ZIP"

# 3b. LoopMind Stack (AU + VST3): signed, notarized and stapled together, one separate download
STACK_ZIP=
STACK_DIR="$ROOT/build/LoopMindStack_artefacts/Release"
if [ -d "$STACK_DIR/AU/LoopMind Stack.component" ] && [ -d "$STACK_DIR/VST3/LoopMind Stack.vst3" ]; then
  PS="$STAGE/LoopMind Stack"
  mkdir -p "$PS"
  ditto "$STACK_DIR/AU/LoopMind Stack.component" "$PS/LoopMind Stack.component"
  ditto "$STACK_DIR/VST3/LoopMind Stack.vst3" "$PS/LoopMind Stack.vst3"
  for b in "$PS/LoopMind Stack.component" "$PS/LoopMind Stack.vst3"; do
    codesign --force --deep --options runtime --timestamp --sign "$IDENTITY" "$b"
    codesign --verify --deep --strict "$b"
  done
  ditto -c -k --keepParent "$PS" "$OUT/notarize-stack.zip"
  xcrun notarytool submit "$OUT/notarize-stack.zip" --keychain-profile "$PROFILE" --wait
  xcrun stapler staple "$PS/LoopMind Stack.component"
  xcrun stapler staple "$PS/LoopMind Stack.vst3"
  cat > "$PS/Install.txt" <<TXT
LoopMind Stack $VERSION (AU + VST3, Apple Silicon)

Copy "LoopMind Stack.component" to ~/Library/Audio/Plug-Ins/Components
and "LoopMind Stack.vst3" to ~/Library/Audio/Plug-Ins/VST3, then restart your DAW.

Setup: Live on the guitar track, Loop on each loop track (or one on a summing stack),
Bus on the stereo out. Instances in the same group share one setting.
TXT
  STACK_ZIP="$OUT/LoopMind-Stack_${VERSION}_macOS_$ARCH.zip"
  rm -f "$OUT/notarize-stack.zip" "$STACK_ZIP"
  ditto -c -k --keepParent "$PS" "$STACK_ZIP"
  (cd "$OUT" && shasum -a 256 "$(basename "$STACK_ZIP")" >> SHA256SUMS-macos.txt)
  say "built $STACK_ZIP"
else
  say "no LoopMind Stack bundles in build/LoopMindStack_artefacts: skipped"
fi

UPLOAD="\"$ZIP\" \"$OUT/SHA256SUMS-macos.txt\""
[ -n "$STACK_ZIP" ] && UPLOAD="$UPLOAD \"$STACK_ZIP\""
echo
echo "Nothing was uploaded. To publish (versioned release first, the feed LAST):"
echo
echo "  gh release view v$VERSION --repo $REPO >/dev/null 2>&1 || gh release create v$VERSION --repo $REPO --title \"LoopMind $VERSION\" --notes-file \"$NOTES\""

# 4. sign + feed here when this Mac holds the update key; else the Windows machine does it
TOOL="$ROOT/build/LoopMindUpdateTool_artefacts/Release/LoopMindUpdateTool"
[ -x "$TOOL" ] || TOOL="$ROOT/build/LoopMindUpdateTool_artefacts/LoopMindUpdateTool"
if [ -f "$KEY" ] && [ -x "$TOOL" ]; then
  "$TOOL" sign --key "$KEY" --file "$ZIP" --version "$VERSION" >/dev/null
  "$TOOL" verify --file "$ZIP" --sig "$ZIP.minisig" --version "$VERSION"
  FEED="$OUT/latest.json"
  if [ "$FETCH" = 1 ] && command -v gh >/dev/null 2>&1; then
    gh release download "$FEED_TAG" --repo "$REPO" --pattern latest.json --dir "$OUT" --clobber >/dev/null 2>&1 \
      && say "merging into the published feed" || say "no published feed: starting a new latest.json"
  fi
  "$TOOL" feed --feed "$FEED" --platform "darwin-$ARCH" --version "$VERSION" \
    --url "https://github.com/$REPO/releases/download/v$VERSION/$(basename "$ZIP")" \
    --file "$ZIP" --sig "$ZIP.minisig" --notes-file "$NOTES"
  echo "  gh release upload v$VERSION --repo $REPO --clobber $UPLOAD \"$ZIP.minisig\""
  echo "  gh release view $FEED_TAG --repo $REPO >/dev/null 2>&1 || gh release create $FEED_TAG --repo $REPO --prerelease --latest=false --title \"LoopMind update feed\" --notes \"The fixed feed LoopMind's updater reads. Do not delete or rename.\""
  echo "  gh release upload $FEED_TAG --repo $REPO --clobber \"$FEED\""
else
  echo "  gh release upload v$VERSION --repo $REPO --clobber $UPLOAD"
  echo
  echo "This Mac has no update key: after the upload, on the Windows machine run"
  echo "  .\\tools\\release\\sign-from-release.ps1 -Version $VERSION -Arch $ARCH"
fi
echo
echo "The repo has no workflows, so none of this starts a GitHub Actions run."
