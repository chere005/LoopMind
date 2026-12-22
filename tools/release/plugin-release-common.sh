# Shared by plugins/<name>/tools/release-mac.sh (sourced, not run). One plugin = its own version
# (project(<Target> VERSION x.y.z) in plugins/<name>/CMakeLists.txt), release notes
# (plugins/<name>/docs/releases/<v>.md), tag (<name>-v<v>) and assets. It never builds or bumps
# the app, and uploads NOTHING: it prints the gh commands.
#
# The caller sets, then calls plugin_release_mac "$@":
#   PLUGIN_SLUG    folder and tag prefix            stack      (tag stack-v1.0.0)
#   PLUGIN_NAME    product and bundle name          "LoopMind Stack"
#   PLUGIN_TARGET  CMake target / artefacts dir     LoopMindStack
#   PLUGIN_ASSET   zip file prefix                  LoopMind-Stack
#   PLUGIN_TESTS   ctest names to run (regex)       '^StackPlugin$' (these live in LoopMindTests)
#   plugin_install_text   a function printing Install.txt (uses $VERSION)

pr_die() { echo "release-mac: $*" >&2; exit 1; }
pr_say() { echo "release-mac: $*" >&2; }

plugin_release_mac() {
  REPO=chere005/LoopMind
  PLUGIN_DIR="$ROOT/plugins/$PLUGIN_SLUG"
  [ $# -ge 1 ] || { sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
  VERSION=$1; shift
  IDENTITY=${LOOPMIND_SIGN_IDENTITY:-}
  PROFILE=${LOOPMIND_NOTARY_PROFILE:-}
  NOTES=; SKIP_BUILD=0; SKIP_CHECKS=0; DRY=0
  CHECKS_DIR="$ROOT/build-checks"
  while [ $# -gt 0 ]; do
    case "$1" in
      --identity) IDENTITY=${2:?}; shift 2 ;;
      --notary-profile) PROFILE=${2:?}; shift 2 ;;
      --notes-file) NOTES=${2:?}; shift 2 ;;
      --checks-dir) CHECKS_DIR=${2:?}; shift 2 ;;
      --skip-build) SKIP_BUILD=1; shift ;;
      --skip-checks) SKIP_CHECKS=1; shift ;;
      --dry-run) DRY=1; shift ;;
      *) pr_die "unknown option $1" ;;
    esac
  done

  printf '%s' "$VERSION" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' || pr_die "not a plain version: $VERSION"
  CURRENT=$(sed -n "s/^project($PLUGIN_TARGET VERSION \([0-9.]*\).*/\1/p" "$PLUGIN_DIR/CMakeLists.txt")
  [ "$CURRENT" = "$VERSION" ] || pr_die "plugins/$PLUGIN_SLUG/CMakeLists.txt says '$CURRENT', not $VERSION (bump it there and commit)"
  if [ "$DRY" = 0 ]; then
    [ -n "$IDENTITY" ] || pr_die "no --identity / LOOPMIND_SIGN_IDENTITY (a Developer ID Application certificate)"
    [ -n "$PROFILE" ] || pr_die "no --notary-profile / LOOPMIND_NOTARY_PROFILE (xcrun notarytool store-credentials)"
  fi
  ARCH=universal_aarch64_x86_64
  MAC_TARGETS="-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64"

  OUT="$PLUGIN_DIR/dist/$VERSION"
  [ "$DRY" = 0 ] || OUT="$PLUGIN_DIR/dist/$VERSION-dry-run"
  mkdir -p "$OUT"
  if [ -z "$NOTES" ]; then
    NOTES="$PLUGIN_DIR/docs/releases/$VERSION.md"
    [ -f "$NOTES" ] || { [ "$DRY" = 1 ] && NOTES="$OUT/notes.md" && echo "$PLUGIN_NAME $VERSION" > "$NOTES" \
      || pr_die "no $NOTES (write the release notes first)"; }
  fi
  [ -f "$NOTES" ] || pr_die "no notes file $NOTES"

  # 1. build the plugin ALONE (its own build dir; the app is not built)
  BUILD="$PLUGIN_DIR/build"
  if [ "$SKIP_BUILD" = 0 ]; then
    # shellcheck disable=SC2086
    cmake -S "$PLUGIN_DIR" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release ${LOOPMIND_CMAKE_ARGS:-} "$MAC_TARGETS" >&2 || pr_die "configure failed"
    cmake --build "$BUILD" --parallel >&2 || pr_die "build failed"
  fi
  ART="$BUILD/${PLUGIN_TARGET}_artefacts/Release"
  TAG="$PLUGIN_SLUG-v$VERSION"
  NOTICES="$BUILD/Licenses/$TAG.txt"
  [ -s "$NOTICES" ] || pr_die "missing notices for $TAG (rebuild without --skip-build)"
  AU="$ART/AU/$PLUGIN_NAME.component"
  VST3="$ART/VST3/$PLUGIN_NAME.vst3"
  [ -d "$AU" ] && [ -d "$VST3" ] || pr_die "no AU / VST3 bundles in $ART"
  for b in "$AU" "$VST3"; do
    GOT=$(lipo -archs "$b/Contents/MacOS/$PLUGIN_NAME" | tr ' ' '\n' | sort | xargs)   # -verify_arch's order differs between lipos
    [ "$GOT" = "arm64 x86_64" ] || pr_die "missing Apple Silicon or Intel slice in $b (it has '$GOT')"
    BUILT=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$b/Contents/Info.plist")
    [ "$BUILT" = "$VERSION" ] || pr_die "$(basename "$b") is $BUILT, not $VERSION (rebuild without --skip-build)"
  done

  # 2. the plugin's tests (they live in LoopMindTests; the app and plugins are not built for this)
  if [ "$SKIP_CHECKS" = 0 ]; then
    if [ ! -f "$CHECKS_DIR/CMakeCache.txt" ]; then
      # shellcheck disable=SC2086
      cmake -S "$ROOT" -B "$CHECKS_DIR" -DCMAKE_BUILD_TYPE=Release -DLOOPMIND_BUILD_APP=OFF \
        -DLOOPMIND_BUILD_STACK=OFF -DLOOPMIND_BUILD_UPDATE_TOOL=OFF -DLOOPMIND_BUILD_RENDER=OFF ${LOOPMIND_CMAKE_ARGS:-} "$MAC_TARGETS" >&2 \
        || pr_die "configure of the test build failed"
    fi
    cmake --build "$CHECKS_DIR" --target LoopMindTests --parallel >&2 || pr_die "test build failed"
    ctest --test-dir "$CHECKS_DIR" --output-on-failure -R "$PLUGIN_TESTS" >&2 || pr_die "plugin tests failed"
  fi

  # 3. stage; Developer ID + hardened runtime; notarize; staple (AU + VST3 together)
  STAGE="$OUT/stage"
  PS="$STAGE/$PLUGIN_NAME"
  rm -rf "$STAGE"; mkdir -p "$PS"
  ditto "$AU" "$PS/$PLUGIN_NAME.component"
  ditto "$VST3" "$PS/$PLUGIN_NAME.vst3"
  if [ "$DRY" = 0 ]; then
    for b in "$PS/$PLUGIN_NAME.component" "$PS/$PLUGIN_NAME.vst3"; do
      codesign --force --deep --options runtime --timestamp --sign "$IDENTITY" "$b"
      codesign --verify --deep --strict "$b"
    done
    ditto -c -k --keepParent "$PS" "$OUT/notarize.zip"
    xcrun notarytool submit "$OUT/notarize.zip" --keychain-profile "$PROFILE" --wait
    xcrun stapler staple "$PS/$PLUGIN_NAME.component"
    xcrun stapler staple "$PS/$PLUGIN_NAME.vst3"
    for b in "$PS/$PLUGIN_NAME.component" "$PS/$PLUGIN_NAME.vst3"; do
      xcrun stapler validate "$b"
      codesign --verify --deep --strict "$b"
    done
    rm -f "$OUT/notarize.zip"
  else
    pr_say "dry run: not signing, notarizing or stapling"
  fi
  plugin_install_text > "$PS/Install.txt"
  cp "$ROOT/LICENSE" "$PS/LICENSE.txt"
  cp "$NOTICES" "$PS/ThirdPartyNotices.txt"
  SUFFIX=; [ "$DRY" = 0 ] || SUFFIX=_UNSIGNED
  ZIP="$OUT/${PLUGIN_ASSET}_${VERSION}_macOS_${ARCH}${SUFFIX}.zip"
  rm -f "$ZIP"
  ditto -c -k --keepParent "$PS" "$ZIP"
  (cd "$OUT" && shasum -a 256 "$(basename "$ZIP")" > SHA256SUMS-macos.txt)
  pr_say "built $ZIP"

  echo
  echo "Nothing was uploaded. To publish (the plugin's own release; not the app's, and not marked Latest):"
  echo
  echo "  gh release view $TAG --repo $REPO >/dev/null 2>&1 || gh release create $TAG --repo $REPO --title \"$PLUGIN_NAME $VERSION\" --notes-file \"$NOTES\" --latest=false"
  echo "  gh release upload $TAG --repo $REPO --clobber \"$ZIP\" \"$OUT/SHA256SUMS-macos.txt\""
  echo
  echo "The Windows zip comes from plugins/$PLUGIN_SLUG/tools/release-win.ps1 and goes to the same release."
  echo "The repo has no workflows, so none of this starts a GitHub Actions run."
}
