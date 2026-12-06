<#
  Sign the macOS update that the Mac uploaded to release v<version>, on the machine that holds the
  update key, and add it to latest.json (the Windows entry is kept). Mirrors MindSuite's
  tools/publish-update-from-release.sh. Uploads NOTHING: it prints the gh commands.

    .\tools\release\sign-from-release.ps1 -Version 0.6.0 [-Arch aarch64] [-NotesFile ...] [-Key ...] [-OutDir dist\0.6.0]

  Reads with gh (no Actions run): LoopMind_<v>_<arch>.app.zip and SHA256SUMS-macos.txt from v<v>,
  and the published latest.json. The zip must match SHA256SUMS-macos.txt. Apple's checks
  (Developer ID, Team ID, hardened runtime, notarization, version) are made by the Mac script
  before upload and again by every installed copy before it installs (src/update/MacUpdate.cpp);
  this side signs exactly the bytes that were uploaded.
#>
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [ValidateSet('aarch64', 'x86_64')][string]$Arch = 'aarch64',
    [string]$NotesFile,
    [string]$Key = (Join-Path $env:USERPROFILE '.loopmind\update-key\loopmind-update.key'),
    [string]$OutDir,
    [switch]$NoFetchFeed
)
. (Join-Path $PSScriptRoot 'ReleaseCommon.ps1')

if (-not (Test-PlainVersion $Version)) { Fail "not a plain x.y.z version: $Version" }
if (-not (Test-Path $Key)) { Fail "no update key at $Key" }
if (-not (Get-Command gh -ErrorAction SilentlyContinue)) { Fail 'gh is not installed' }
if (-not $OutDir) { $OutDir = Join-Path $script:RepoRoot "dist\$Version" }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

$name = "LoopMind_${Version}_$Arch.app.zip"
$tag = "v$Version"
& gh release download $tag --repo $script:Repo --dir $OutDir --clobber --pattern $name --pattern 'SHA256SUMS-macos.txt'
if ($LASTEXITCODE -ne 0) { Fail "could not download $name and SHA256SUMS-macos.txt from $tag (did the Mac upload them?)" }
$zip = Join-Path $OutDir $name
$sums = Join-Path $OutDir 'SHA256SUMS-macos.txt'
if (-not (Test-Path $zip) -or -not (Test-Path $sums)) { Fail "$tag lacks $name or SHA256SUMS-macos.txt" }
$listed = Get-Content $sums | Where-Object { $_ -match "^([0-9a-f]{64})\s+\*?$([regex]::Escape($name))$" } | Select-Object -First 1
if (-not $listed) { Fail "SHA256SUMS-macos.txt does not list $name" }
$expected = ($listed -split '\s+')[0]
if ((Get-FileHash -Algorithm SHA256 $zip).Hash.ToLower() -ne $expected) { Fail "$name does not match SHA256SUMS-macos.txt" }
Say "$name matches SHA256SUMS-macos.txt"

if (-not $NotesFile) {
    $candidate = Join-Path $script:RepoRoot "docs\releases\$Version.md"
    $NotesFile = if (Test-Path $candidate) { $candidate } else { Join-Path $OutDir 'notes.md' }
    if (-not (Test-Path $NotesFile)) { [IO.File]::WriteAllText($NotesFile, "LoopMind $Version`n") }
}

Invoke-UpdateTool sign --key $Key --file $zip --version $Version | Out-Null
$signature = "$zip.minisig"
Invoke-UpdateTool verify --file $zip --sig $signature --version $Version

$feed = Join-Path $OutDir 'latest.json'
if (-not $NoFetchFeed) { Get-PublishedFeed $feed | Out-Null }
$url = "https://github.com/$script:Repo/releases/download/$tag/$name"
Invoke-UpdateTool feed --feed $feed --platform "darwin-$Arch" --version $Version --url $url --file $zip --sig $signature --notes-file $NotesFile
Invoke-UpdateTool check-feed --feed $feed

Show-PublishCommands $Version $NotesFile @($signature) $feed
