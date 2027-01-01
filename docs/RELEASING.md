# Releasing LoopMind (and how its updates work)

LoopMind's updater follows MindSuite's model (`MindSuite/docs/PUBLISH.md`,
`Desktop/updater.cjs`, `Desktop/update-guard.cjs`). Releases are cut **locally** with the scripts
in `tools/release/`. The repo has no GitHub Actions workflows, and none of these steps starts
one. The scripts upload nothing: they print the `gh` commands for you to run.

## The feed

Every installed copy reads **one fixed URL** compiled into it (`src/update/UpdateCore.h`):

```
https://github.com/chere005/LoopMind/releases/download/LoopMind-updates/latest.json
```

`LoopMind-updates` is a dedicated pre-release that is never marked "Latest". Its only asset is
`latest.json`:

```json
{
  "app": "LoopMind",
  "platforms": {
    "windows-x86_64": {
      "version": "0.6.0",
      "notes": "...",
      "pub_date": "2026-12-05T20:00:00Z",
      "url": "https://github.com/chere005/LoopMind/releases/download/v0.6.0/LoopMind_0.6.0_x64-setup.exe",
      "size": 2618140,
      "sha512": "<128 hex>",
      "signature": "<the .minisig text>"
    },
    "darwin-aarch64": { "...": "the same fields; url ends in LoopMind_0.6.0_aarch64.app.zip" },
    "darwin-x86_64": { "...": "the same fields; url ends in LoopMind_0.6.0_x86_64.app.zip" }
  }
}
```

The update files themselves are assets of the versioned release `v<version>`. Before the app
downloads anything, it checks:

- The URL is https under `github.com/chere005/LoopMind/releases/download/<tag>/<file>`. Any other
  host, repo, scheme, query or path is refused. A loopback feed is allowed only through the
  `LOOPMIND_UPDATE_FEED` environment variable, and only for tests and rehearsals.
- The version is a plain x.y.z, **strictly newer** than the running copy. Downgrades and replays
  are refused.
- The size and **SHA-512** of the download match the feed.
- The **minisign Ed25519 signature** verifies against the public key compiled in
  (`src/update/UpdateKey.h`), and its trusted comment carries `version:<that version>`. An older
  signed file cannot be relabelled as a newer version.
- The installer file is checked again right before it runs.

The verifier is the vendored Monocypher library (`third_party/monocypher`), tested against RFC 8032 vectors
and a minisign vector produced by OpenSSL. The signature format is plain minisign, so
`minisign -Vm <file> -P <pubkey>` and MindSuite's `tools/minisign-verify.mjs` verify LoopMind
signatures too.

Until the repo is public, the feed URL answers 404 and the updater stays silent. A manual
"Check for updates..." reports that no update information is available.

## The key

- Secret key: `%USERPROFILE%\.loopmind\update-key\loopmind-update.key`, on the Windows release
  machine. It is **outside the repo and never committed**. It is an unencrypted minisign key
  (`minisign -W` format), so file permissions and a private backup protect it.
- Public key: `loopmind-update.pub` sits next to it, and its base64 line is in
  `src/update/UpdateKey.h`.
- `tools\release\new-update-key.ps1 [-Embed]` creates the key once and refuses to overwrite one.
- `LoopMindUpdateTool sign` refuses any key whose public half is not the one compiled into the
  app. A feed signed with another key would silently strand every installed copy.

**Owner: back up the key folder privately** (password manager or offline). Without it, no update
can ever be signed for the copies already installed.

### Rotating the key

Installed copies trust only the key they were built with. To rotate:

1. Ship a release, signed with the **old** key, whose `UpdateKey.h` holds the **new** key.
2. Wait until the copies you care about have installed that release.
3. Sign later releases with the new key.

There is no dual-key support yet. Add it to `trustedPublicKey()` if a rotation is ever needed.

## Cutting a release

### Windows (this machine)

```powershell
.\tools\release\release-win.ps1 -Version 0.6.0 -Bump            # -NotesFile docs\releases\0.6.0.md (optional)
```

1. Checks that the version is newer, and sets `project(LoopMind VERSION 0.6.0)` in
   `CMakeLists.txt` (`-Bump`). Commit that change with the release.
2. Runs `.\build.ps1`: Release build plus every ctest suite.
3. Builds the per-user NSIS installer `dist\0.6.0\LoopMind_0.6.0_x64-setup.exe` from
   `installer\windows\LoopMind.nsi`. NSIS comes from `LOOPMIND_MAKENSIS`, `PATH`, a per-user
   or system install, or electron-builder's cached copy. The script stops with instructions if
   none is found.
4. Signs the installer (`.minisig`) and verifies the signature.
5. Merges the installer into `dist\0.6.0\latest.json`. It first reads the published feed (a
   read-only `gh release download`) so the macOS entry is kept. Then it writes
   `SHA256SUMS-windows.txt`.
6. **Prints** the commands, in order: create `v0.6.0` and upload the installer, its signature
   and the sums; create `LoopMind-updates` once (pre-release, not Latest); upload `latest.json`
   **last**.

The installer is not Authenticode signed, the same decision as MindSuite on Windows: integrity
rests on HTTPS, the SHA-512 and the Ed25519 signature. The installer:

- installs to `%LOCALAPPDATA%\Programs\LoopMind` with a Start-menu shortcut and an Apps &
  features entry (HKCU), and needs no admin rights;
- accepts `/S` (silent), `/UPDATE` (waits up to 60 s for LoopMind to quit) and `/RELAUNCH`;
- never touches settings (`%APPDATA%\LoopMind`), projects or `Documents\LoopMind`, and neither
  does its uninstaller.

`tools\release\rehearse-installer.ps1` checks all of this in a scratch folder under its own
shortcut and Apps entry, so the real install is never touched.

A copy installed by hand, by copying `build\...\Release` into `Programs\LoopMind`, does not
update itself. The updater accepts only the copy that has the installer's uninstaller beside it.
Running the installer once over it turns it into an installed copy.

### macOS (the Mac)

```sh
sh tools/release/release-mac.sh 0.6.0 --identity "Developer ID Application: NAME (TEAMID)" --notary-profile loopmind
```

1. Builds and tests the version that `CMakeLists.txt` names, for Apple silicon **and** Intel
   (`--arch "aarch64 x86_64"`, the default; `--arch x86_64` for one). Bump it on Windows, commit,
   then pull on the Mac. The Mac's own arch builds in `build/` with `./build.sh`; the other in
   `build-<arch>/` with `CMAKE_OSX_ARCHITECTURES`, reusing `build/_deps`. Intel tests run under
   Rosetta on Apple silicon; an Intel Mac builds the Apple silicon app without running its tests.
2. Signs each app with the Developer ID and the hardened runtime, using
   `installer/macos/LoopMind.entitlements` (audio input).
3. Notarizes the app (`xcrun notarytool --wait`), staples it, and checks it with `spctl`.
   With `ASC_KEY_ID` and `ASC_ISSUER_ID` set it uses that App Store Connect key instead of the saved
   profile, so it also works while the Mac's screen is locked.
4. Zips each stapled app as `dist/0.6.0/LoopMind_0.6.0_<arch>.app.zip` with `ditto`, and writes
   one `SHA256SUMS-macos.txt` listing every Mac zip (a later `--arch` run replaces only its own line).
5. If this Mac holds the update key, signs each zip and merges `darwin-aarch64` and
   `darwin-x86_64` into `latest.json`. Otherwise it prints the upload commands, and the Windows
   machine signs them, once per arch:

```powershell
.\tools\release\sign-from-release.ps1 -Version 0.6.0 -Arch aarch64   # after the Mac uploaded the zips to v0.6.0
.\tools\release\sign-from-release.ps1 -Version 0.6.0 -Arch x86_64
```

`release-mac.sh <v> --dry-run [--arch x86_64]` builds, tests and zips ad-hoc signed into `dist/<v>-dry-run`, with no
Developer ID, notarization, update signature or feed.

`sign-from-release.ps1` mirrors MindSuite's `publish-update-from-release.sh`. It downloads the
zip and `SHA256SUMS-macos.txt` from `v0.6.0` and checks the zip against the sums. Then it signs
the zip, merges that arch's `darwin-<arch>` entry into the published feed, and prints the uploads.

Before installing, every installed Mac copy checks the app inside the zip, as
`update-guard.cjs` does:

- exactly one `LoopMind.app`;
- `codesign --verify --deep --strict`;
- bundle id `com.loopmind.app`;
- a Developer ID with the **same Team ID** as the running copy;
- the hardened runtime and a secure timestamp;
- `spctl` reports "Notarized Developer ID";
- `CFBundleShortVersionString` equals the feed version and is newer than the running copy.

The copy must also be running from a writable, non-translocated location (for example
/Applications, not the disk image). After LoopMind quits, a small helper swaps in the new app,
rolls back on failure, and reopens LoopMind.

## Plugins

LoopMind Stack and LoopMind Pedalboard are independent plugins, not parts of the app. Each lives in
`plugins/<name>/` with its own CMake project and **own version** (`project(... VERSION x.y.z)` in
its `CMakeLists.txt`), release notes (`plugins/<name>/docs/releases/<v>.md`), tag
`<name>-v<x.y.z>` (`stack-v1.0.0`, `pedalboard-v1.0.0`) and GitHub release with its own assets. A plugin is built and
released without building or bumping the app, and an app release carries no plugin assets.

```
sh plugins/stack/tools/release-mac.sh <v> --identity "Developer ID Application: ..." --notary-profile <profile>   # Mac: sign, notarize, zip
.\plugins\stack\tools\release-win.ps1 -Version <v>                                                            # Windows: VST3 zip + signature
```

LoopMind Pedalboard is the same with `plugins/pedalboard/tools/` (tag `pedalboard-v<v>`, assets
`LoopMind-Pedalboard_<v>_macOS_universal_aarch64_x86_64.zip` and `..._Windows_x64.zip`).
The Mac lane builds both plug-in formats for Apple Silicon and Intel and checks each binary for both architectures.
Pedalboard runs its mapping, presets, live, realtime and effects tests as well as InputFxClicks and MixerFxStack.
On a Mac, before releasing, check the Audio Unit: copy the built `.component` to
`~/Library/Audio/Plug-Ins/Components` and run `auval -v aumf Lpbd Lpmd`; on Windows load the VST3 in a
host and press a switch with host MIDI (the FBV's own port is the DAW's there).

Both print the `gh release create <name>-v<v>` / `gh release upload` commands (the plugin release
is not marked Latest) and upload nothing; the Mac and Windows zips go to the same release. Add
`--dry-run` to the Mac script to package unsigned. The plugins' tests stay in `LoopMindTests`; the
scripts run just those. Common logic: `tools/release/plugin-release-common.{sh,ps1}`; a new plugin
copies `plugins/stack/tools/` and edits the few variables at the top. Plugins are not in the update
feed (they have no updater).

## How the app behaves (both platforms)

- Checks for an update about 20 s after launch, then every 12 h. The **About LoopMind > Check
  automatically** switch turns this off. **Check for updates...** checks now.
- Offers each version once per launch, with **Download**, **Skip this version** or **Later**.
  A skipped version is offered again only by a manual check.
- While the transport is running or anything is armed, counting in, recording or overdubbing,
  it shows a small badge at the top right instead of a dialog. Click the badge to see the offer.
- Downloads only after **Download** and verifies the file as above. **Restart to update** is
  offered only when the transport is stopped; otherwise the update waits behind the badge.
- Installs only when nothing plays or records, and offers to save an unsaved session first
  (Save, Don't save, Cancel). It then quits cleanly: the audio device closes and the settings
  are saved. Windows runs `setup.exe /S /UPDATE /RELAUNCH`, and the Mac runs the swap helper.
  LoopMind then reopens.
- Downloads go to `%LOCALAPPDATA%\LoopMind\Updates` (Windows) or
  `~/Library/Caches/LoopMind/Updates` (macOS). Leftovers are removed at the next launch.

## Rehearsing without GitHub

- `ctest -R Update` (part of `.\build.ps1`): `UpdateLoopback` serves a feed and a signed fake
  installer on 127.0.0.1 and runs the whole Windows path, up to a stubbed launch of the
  installer. It also checks that a tampered hash, a tampered file, another key, another
  version's signature, a wrong size, an older version and an off-domain URL are all refused.
- `tools\release\rehearse-installer.ps1`: the real installer (silent install with the `/UPDATE`
  wait, then uninstall) in a scratch folder.
- `release-win.ps1 -SkipBuild -NoFetchFeed -OutDir <scratch>` builds the installer, signature
  and feed without reading anything from GitHub.

## Who does what

| Scripted | Owner |
|---|---|
| version bump, build, tests, installer, hashes, signatures, latest.json, checksums | run the printed `gh release` commands (the feed last) |
| Mac signing, notarization and stapling (`release-mac.sh`) | a Developer ID Application certificate and a `notarytool` keychain profile on the Mac |
| refusing a key the app does not trust, a version that is not newer, or a malformed feed | keep the update key backed up; never commit it |
| | make the repo public at 1.0; until then installed copies see no updates |
