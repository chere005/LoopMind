#!/bin/sh
# Cut a LoopMind macOS release LOCALLY on the Mac (no GitHub Actions): build + test, Developer ID
# signing with the hardened runtime, notarization + stapling, the update zips, and (when this Mac
# holds the update key) their minisign signatures and latest.json entries. Uploads NOTHING: it
# prints the gh commands. Builds Apple silicon AND Intel by default.
#
#   sh tools/release/release-mac.sh <version> [--identity "Developer ID Application: NAME (TEAMID)"]
#                                   [--notary-profile PROFILE] [--key FILE] [--notes-file FILE]
#                                   [--arch "aarch64 x86_64"] [--skip-build] [--no-fetch-feed] [--dry-run]
#
#   --identity        codesign identity (default: $LOOPMIND_SIGN_IDENTITY)
#   --notary-profile  `xcrun notarytool store-credentials` profile (default: $LOOPMIND_NOTARY_PROFILE)
#                     Not needed with ASC_KEY_ID and ASC_ISSUER_ID set: it then notarizes with that App
#                     Store Connect key (~/.appstoreconnect/private_keys/AuthKey_<id>.p8), which also
#                     works while the Mac's screen is locked (the saved profile does not).
#   --key             update secret key (default: ~/.loopmind/update-key/loopmind-update.key). Without
#                     it the zips are left for the Windows machine: upload them, then run
#                     tools\release\sign-from-release.ps1 -Version <version> -Arch <arch> there.
#   --arch            which Macs to build for (default: "aarch64 x86_64"). The Mac's own arch builds in
#                     build/ (./build.sh); the other in build-<arch>/ with CMAKE_OSX_ARCHITECTURES.
#                     Intel tests run on Apple silicon under Rosetta.
#   LOOPMIND_CMAKE_ARGS  extra configure arguments for the other arch's build (toolchain, ...)
#   --dry-run         build, test and zip ad-hoc signed into dist/<v>-dry-run: no Developer ID,
#                     notarization, update signature or feed.
#
# Output (dist/ is git-ignored): dist/<v>/LoopMind_<v>_<arch>.app.zip for each arch, one
# SHA256SUMS-macos.txt listing them all and, with the key, .minisig files + latest.json.
# Plugins (Stack, ...) release on their own: plugins/<name>/tools/.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd -P)
REPO=chere005/LoopMind
FEED_TAG=LoopMind-updates
die() { echo "release-mac: $*" >&2; exit 1; }
say() { echo "release-mac: $*" >&2; }

[ $# -ge 1 ] || { sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
VERSION=$1; shift
IDENTITY=${LOOPMIND_SIGN_IDENTITY:-}
PROFILE=${LOOPMIND_NOTARY_PROFILE:-}
KEY="$HOME/.loopmind/update-key/loopmind-update.key"
NOTES=
SKIP_BUILD=0
FETCH=1
DRY=0
ARCHS=${LOOPMIND_MAC_ARCHS:-"aarch64 x86_64"}
while [ $# -gt 0 ]; do
  case "$1" in
    --identity) IDENTITY=${2:?}; shift 2 ;;
    --notary-profile) PROFILE=${2:?}; shift 2 ;;
    --key) KEY=${2:?}; shift 2 ;;
    --notes-file) NOTES=${2:?}; shift 2 ;;
    --arch) ARCHS=${2:?}; shift 2 ;;
    --skip-build) SKIP_BUILD=1; shift ;;
    --no-fetch-feed) FETCH=0; shift ;;
    --dry-run) DRY=1; shift ;;
    *) die "unknown option $1" ;;
  esac
done

printf '%s' "$VERSION" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' || die "not a plain version: $VERSION"
CURRENT=$(sed -n 's/^project(LoopMind VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")
[ "$CURRENT" = "$VERSION" ] || die "CMakeLists.txt says $CURRENT, not $VERSION (bump it on Windows with release-win.ps1 -Bump, commit, pull)"
if [ "$DRY" = 0 ]; then
  [ -n "$IDENTITY" ] || die "no --identity / LOOPMIND_SIGN_IDENTITY (a Developer ID Application certificate)"
  if [ -n "${ASC_KEY_ID:-}" ] && [ -n "${ASC_ISSUER_ID:-}" ]; then
    ASC_KEY="$HOME/.appstoreconnect/private_keys/AuthKey_$ASC_KEY_ID.p8"
    [ -f "$ASC_KEY" ] || die "ASC_KEY_ID is set, but its key file is not in ~/.appstoreconnect/private_keys"
  else
    ASC_KEY=
    [ -n "$PROFILE" ] || die "no --notary-profile / LOOPMIND_NOTARY_PROFILE (xcrun notarytool store-credentials)"
  fi
fi
case "$(uname -m)" in arm64) HOST=aarch64 ;; x86_64) HOST=x86_64 ;; *) die "unknown architecture $(uname -m)" ;; esac
for a in $ARCHS; do
  case "$a" in aarch64|x86_64) ;; *) die "--arch takes aarch64 and/or x86_64, not $a" ;; esac
done
[ -n "$ARCHS" ] || die "--arch is empty"

OUT="$ROOT/dist/$VERSION"
[ "$DRY" = 0 ] || OUT="$ROOT/dist/$VERSION-dry-run"
mkdir -p "$OUT"
[ -n "$NOTES" ] || { [ -f "$ROOT/docs/releases/$VERSION.md" ] && NOTES="$ROOT/docs/releases/$VERSION.md" || { NOTES="$OUT/notes.md"; [ -f "$NOTES" ] || echo "LoopMind $VERSION" > "$NOTES"; }; }

builddir() { [ "$1" = "$HOST" ] && echo "$ROOT/build" || echo "$ROOT/build-$1"; }
cmake_arch() { [ "$1" = aarch64 ] && echo arm64 || echo x86_64; }

# The Mac's own arch: build.sh (build/). The other: its own build dir, reusing build/'s JUCE and
# Eigen downloads when they are there, then the same tests (Intel ones under Rosetta).
build_arch() {
  if [ "$1" = "$HOST" ]; then
    (cd "$ROOT" && ./build.sh) || die "build or tests failed ($1)"
    return
  fi
  # Real paths: a symlinked build dir or _deps (say onto an external build volume) leaves ninja
  # forever re-running CMake ("manifest still dirty").
  mkdir -p "$(builddir "$1")"
  B=$(cd -P "$(builddir "$1")" && pwd)
  set -- "$1" -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="$(cmake_arch "$1")" -DLOOPMIND_BUILD_APP=ON
  for dep in juce eigen_demucs; do
    up=$(echo "$dep" | tr '[:lower:]' '[:upper:]')
    [ -d "$ROOT/build/_deps/$dep-src" ] && set -- "$@" "-DFETCHCONTENT_SOURCE_DIR_$up=$(cd -P "$ROOT/build/_deps/$dep-src" && pwd)"
  done
  A=$1; shift
  GEN=; command -v ninja >/dev/null 2>&1 && GEN="-G Ninja"
  # shellcheck disable=SC2086
  cmake -S "$ROOT" -B "$B" $GEN "$@" ${LOOPMIND_CMAKE_ARGS:-} || die "configure failed ($A)"
  cmake --build "$B" --config Release --parallel || die "build failed ($A)"
  if [ "$A" = x86_64 ] && [ "$HOST" = aarch64 ] && ! /usr/bin/arch -x86_64 /usr/bin/true 2>/dev/null; then
    die "Intel tests need Rosetta: softwareupdate --install-rosetta --agree-to-license"
  fi
  if [ "$A" = aarch64 ] && [ "$HOST" = x86_64 ]; then
    say "an Intel Mac cannot run the Apple silicon tests; built only ($A)"
  else
    ctest --test-dir "$B" --output-on-failure -C Release || die "tests failed ($A)"
    grep -h '^SKIPPED ' "$B/Testing/Temporary/LastTest.log" || true   # why a timing test was skipped
  fi
}

# 1-3 per arch: build + every ctest suite, sign, notarize, staple, zip
ZIPS=
for ARCH in $ARCHS; do
  [ "$SKIP_BUILD" = 1 ] || build_arch "$ARCH"
  B=$(builddir "$ARCH")
  APP=$(ls -d "$B"/LoopMind_artefacts/Release/LoopMind.app 2>/dev/null || ls -d "$B"/LoopMind_artefacts/LoopMind.app 2>/dev/null || true)
  [ -n "$APP" ] && [ -d "$APP" ] || die "no LoopMind.app in $B/LoopMind_artefacts"
  BUILT=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$APP/Contents/Info.plist")
  [ "$BUILT" = "$VERSION" ] || die "the $ARCH app is $BUILT, not $VERSION"
  GOT=$(lipo -archs "$APP/Contents/MacOS/LoopMind")
  [ "$GOT" = "$(cmake_arch "$ARCH")" ] || die "the $ARCH app's binary is '$GOT'"

  STAGE="$OUT/stage-$ARCH"
  rm -rf "$STAGE"; mkdir -p "$STAGE"
  ditto "$APP" "$STAGE/LoopMind.app"
  cmp "$ROOT/LICENSE" "$STAGE/LoopMind.app/Contents/Resources/Licenses/LoopMind.txt" \
    || die "the packaged license is missing or stale ($ARCH). Rebuild without --skip-build."
  ZIP="$OUT/LoopMind_${VERSION}_$ARCH.app.zip"
  rm -f "$ZIP"
  if [ "$DRY" = 1 ]; then
    codesign --force --deep --sign - "$STAGE/LoopMind.app"
  else
    # Developer ID + hardened runtime (+ the microphone entitlement the hardened runtime needs)
    codesign --force --deep --options runtime --timestamp \
      --entitlements "$ROOT/installer/macos/LoopMind.entitlements" --sign "$IDENTITY" "$STAGE/LoopMind.app"
    codesign --verify --deep --strict "$STAGE/LoopMind.app"
    ditto -c -k --keepParent "$STAGE/LoopMind.app" "$OUT/notarize.zip"
    if [ -n "$ASC_KEY" ]; then
      xcrun notarytool submit "$OUT/notarize.zip" --key "$ASC_KEY" --key-id "$ASC_KEY_ID" --issuer "$ASC_ISSUER_ID" --wait
    else
      xcrun notarytool submit "$OUT/notarize.zip" --keychain-profile "$PROFILE" --wait
    fi
    xcrun stapler staple "$STAGE/LoopMind.app"
    spctl --assess --type execute --verbose=4 "$STAGE/LoopMind.app" 2>&1 | grep -q 'source=Notarized Developer ID' \
      || die "Gatekeeper does not see a notarized Developer ID app ($ARCH)"
    rm -f "$OUT/notarize.zip"
  fi
  ditto -c -k --keepParent "$STAGE/LoopMind.app" "$ZIP"
  ZIPS="$ZIPS $ZIP"
  say "built $ZIP"
done

# One sums file for every Mac zip: this run's lines replace their own, other arches' lines stay.
SUMS="$OUT/SHA256SUMS-macos.txt"
touch "$SUMS"
for ZIP in $ZIPS; do
  N=$(basename "$ZIP")
  grep -v "  $N\$" "$SUMS" > "$SUMS.tmp" || true
  (cd "$OUT" && shasum -a 256 "$N") >> "$SUMS.tmp"
  mv "$SUMS.tmp" "$SUMS"
done

if [ "$DRY" = 1 ]; then
  say "dry run: ad-hoc signed zips in $OUT, nothing notarized, signed for updates or uploaded"
  exit 0
fi

UPLOAD="\"$SUMS\""
for ZIP in $ZIPS; do UPLOAD="$UPLOAD \"$ZIP\""; done
echo
echo "Nothing was uploaded. To publish (versioned release first, the feed LAST):"
echo
echo "  gh release view v$VERSION --repo $REPO >/dev/null 2>&1 || gh release create v$VERSION --repo $REPO --title \"LoopMind $VERSION\" --notes-file \"$NOTES\""

# 4. sign + feed here when this Mac holds the update key; else the Windows machine does it
TOOL="$ROOT/build/LoopMindUpdateTool_artefacts/Release/LoopMindUpdateTool"
[ -x "$TOOL" ] || TOOL="$ROOT/build/LoopMindUpdateTool_artefacts/LoopMindUpdateTool"
[ -x "$TOOL" ] || TOOL="$(builddir "$(echo $ARCHS | cut -d' ' -f1)")/LoopMindUpdateTool_artefacts/Release/LoopMindUpdateTool"
if [ -f "$KEY" ] && [ -x "$TOOL" ]; then
  FEED="$OUT/latest.json"
  if [ "$FETCH" = 1 ] && command -v gh >/dev/null 2>&1; then
    gh release download "$FEED_TAG" --repo "$REPO" --pattern latest.json --dir "$OUT" --clobber >/dev/null 2>&1 \
      && say "merging into the published feed" || say "no published feed: starting a new latest.json"
  fi
  for ZIP in $ZIPS; do
    ARCH=$(basename "$ZIP" .app.zip | sed 's/^LoopMind_[^_]*_//')   # aarch64 | x86_64 (x86_64 has its own _)
    "$TOOL" sign --key "$KEY" --file "$ZIP" --version "$VERSION" >/dev/null
    "$TOOL" verify --file "$ZIP" --sig "$ZIP.minisig" --version "$VERSION"
    "$TOOL" feed --feed "$FEED" --platform "darwin-$ARCH" --version "$VERSION" \
      --url "https://github.com/$REPO/releases/download/v$VERSION/$(basename "$ZIP")" \
      --file "$ZIP" --sig "$ZIP.minisig" --notes-file "$NOTES"
    UPLOAD="$UPLOAD \"$ZIP.minisig\""
  done
  echo "  gh release upload v$VERSION --repo $REPO --clobber $UPLOAD"
  echo "  gh release view $FEED_TAG --repo $REPO >/dev/null 2>&1 || gh release create $FEED_TAG --repo $REPO --prerelease --latest=false --title \"LoopMind update feed\" --notes \"The fixed feed LoopMind's updater reads. Do not delete or rename.\""
  echo "  gh release upload $FEED_TAG --repo $REPO --clobber \"$FEED\""
else
  echo "  gh release upload v$VERSION --repo $REPO --clobber $UPLOAD"
  echo
  echo "This Mac has no update key: after the upload, on the Windows machine run"
  for ARCH in $ARCHS; do echo "  .\\tools\\release\\sign-from-release.ps1 -Version $VERSION -Arch $ARCH"; done
fi
echo
echo "The repo has no workflows, so none of this starts a GitHub Actions run."
