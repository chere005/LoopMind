<#
  Cut a LoopMind Windows release LOCALLY (no GitHub Actions): build + test, per-user installer,
  SHA-512 + Ed25519 signature, latest.json. It uploads NOTHING: it prints the `gh release` commands.

    .\tools\release\release-win.ps1 -Version 0.6.0 [-Bump] [-NotesFile docs\releases\0.6.0.md]
                                    [-SkipBuild] [-Key <secret key>] [-OutDir dist\0.6.0] [-NoFetchFeed]

  -Bump         set project(LoopMind VERSION ...) in CMakeLists.txt to -Version first (commit it yourself)
  -SkipBuild    reuse build\ (it must already be a Release build of -Version)
  -NoFetchFeed  do not read the published latest.json (start a new one / merge into OutDir's)

  Steps: version checks -> .\build.ps1 (Release, all ctest suites) -> NSIS installer
  (installer\windows\LoopMind.nsi) -> LoopMindUpdateTool sign (key outside the repo, must be the
  one compiled into the app) -> latest.json merged with the published one (the macOS entry is kept)
  -> SHA256SUMS-windows.txt -> the gh commands to run.

  Output (dist\ is git-ignored):
    dist\<v>\LoopMind_<v>_x64-setup.exe(.minisig)   -> release v<v>
    dist\<v>\SHA256SUMS-windows.txt                  -> release v<v>
    dist\<v>\latest.json                             -> release LoopMind-updates (LAST)

  Plugins (Stack, ...) release on their own: plugins\<name>\tools\release-win.ps1.
#>
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [switch]$Bump,
    [string]$NotesFile,
    [switch]$SkipBuild,
    [string]$Key = (Join-Path $env:USERPROFILE '.loopmind\update-key\loopmind-update.key'),
    [string]$OutDir,
    [switch]$NoFetchFeed
)
. (Join-Path $PSScriptRoot 'ReleaseCommon.ps1')

# ---- version ---------------------------------------------------------------------------------
if (-not (Test-PlainVersion $Version)) { Fail "not a plain x.y.z version: $Version" }
$current = Get-ProjectVersion
if ($current -ne $Version) {
    if (-not $Bump) { Fail "CMakeLists.txt says $current; pass -Bump to set it to $Version (or fix -Version)" }
    if ((Compare-Version $Version $current) -le 0) { Fail "$Version is not newer than $current" }
    Set-ProjectVersion $Version
    Say "CMakeLists.txt: $current -> $Version (commit it with the release)"
    if ($SkipBuild) { Fail '-Bump needs a build; drop -SkipBuild' }
}
if (-not (Test-Path $Key)) { Fail "no update key at $Key (tools\release\new-update-key.ps1 creates one; the release machine keeps it)" }

$dirty = git -C $script:RepoRoot status --porcelain --untracked-files=no
if ($dirty) { Say 'warning: the working tree has uncommitted changes; the release is built from them' }

if (-not $OutDir) { $OutDir = Join-Path $script:RepoRoot "dist\$Version" }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path
if (-not $NotesFile) {
    $candidate = Join-Path $script:RepoRoot "docs\releases\$Version.md"
    if (Test-Path $candidate) { $NotesFile = $candidate }
    else {
        $NotesFile = Join-Path $OutDir 'notes.md'
        if (-not (Test-Path $NotesFile)) { [IO.File]::WriteAllText($NotesFile, "LoopMind $Version`n") }
        Say "no docs\releases\$Version.md: using $NotesFile (edit it before publishing)"
    }
}

# ---- build + tests ---------------------------------------------------------------------------
if (-not $SkipBuild) {
    & (Join-Path $script:RepoRoot 'build.ps1') -Config Release
    if ($LASTEXITCODE -ne 0) { Fail 'build or tests failed' }
}
$artefacts = Join-Path $script:RepoRoot 'build\LoopMind_artefacts\Release'
$exe = Join-Path $artefacts 'LoopMind.exe'
if (-not (Test-Path $exe)) { Fail "no $exe" }
$built = (Get-Item $exe).VersionInfo.ProductVersion
if ($built -and -not $built.StartsWith($Version)) { Fail "build\ holds LoopMind $built, not $Version (rebuild without -SkipBuild)" }

# ---- installer -------------------------------------------------------------------------------
$license = Join-Path $artefacts 'Licenses\LoopMind.txt'
if (-not (Test-Path $license) -or (Get-FileHash $license).Hash -ne (Get-FileHash (Join-Path $script:RepoRoot 'LICENSE')).Hash) {
    Fail 'The packaged license is missing or stale. Rebuild without -SkipBuild.'
}
$makensis = Get-MakeNsis
if (-not $makensis) {
    Fail ("NSIS (makensis.exe) not found. Install it per-user without admin: unzip the portable NSIS 3 zip " +
          "(nsis.sourceforge.io) to %LOCALAPPDATA%\Programs\NSIS, or set LOOPMIND_MAKENSIS to makensis.exe.")
}
$name = "LoopMind_${Version}_x64-setup.exe"
$installer = Join-Path $OutDir $name
$nsisArgs = @('/V2', "/DVERSION=$Version", "/DSOURCE_DIR=$artefacts", "/DOUTFILE=$installer")
$icon = Get-ChildItem (Join-Path $script:RepoRoot 'build') -Recurse -Filter icon.ico -ErrorAction SilentlyContinue | Select-Object -First 1
if ($icon) { $nsisArgs += "/DICON=$($icon.FullName)" }
$nsisArgs += (Join-Path $script:RepoRoot 'installer\windows\LoopMind.nsi')
Say "makensis: $makensis"
& $makensis @nsisArgs
if ($LASTEXITCODE -ne 0) { Fail 'makensis failed' }

# ---- sign + feed -----------------------------------------------------------------------------
Invoke-UpdateTool sign --key $Key --file $installer --version $Version | Out-Null
$signature = "$installer.minisig"
Invoke-UpdateTool verify --file $installer --sig $signature --version $Version

$feed = Join-Path $OutDir 'latest.json'
if (-not $NoFetchFeed) { Get-PublishedFeed $feed | Out-Null }
$url = "https://github.com/$script:Repo/releases/download/v$Version/$name"
Invoke-UpdateTool feed --feed $feed --platform windows-x86_64 --version $Version --url $url --file $installer --sig $signature --notes-file $NotesFile
Invoke-UpdateTool check-feed --feed $feed

$assets = @($installer, $signature)
Write-Sha256Sums $OutDir $assets 'SHA256SUMS-windows.txt'
Say "built $installer ($([math]::Round((Get-Item $installer).Length / 1MB, 1)) MB)"
Show-PublishCommands $Version $NotesFile ($assets + @(Join-Path $OutDir 'SHA256SUMS-windows.txt')) $feed
