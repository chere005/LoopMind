<#
  Shared helpers for LoopMind's local release scripts (dot-sourced; nothing here touches the network
  except Get-PublishedFeed, which only READS the current feed with gh).
#>

$ErrorActionPreference = 'Stop'
$script:RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$script:Repo = 'chere005/LoopMind'
$script:FeedTag = 'LoopMind-updates'
$script:DefaultKeyDir = Join-Path $env:USERPROFILE '.loopmind\update-key'
$script:DefaultKey = Join-Path $script:DefaultKeyDir 'loopmind-update.key'

function Fail([string]$message) {
    Write-Host "release: $message" -ForegroundColor Red
    exit 1
}

function Say([string]$message) {
    Write-Host "release: $message"
}

function Test-PlainVersion([string]$v) {
    return $v -match '^\d{1,9}\.\d{1,9}\.\d{1,9}$'
}

function Get-ProjectVersion {
    $cmake = Get-Content (Join-Path $script:RepoRoot 'CMakeLists.txt') -Raw
    if ($cmake -notmatch 'project\(LoopMind VERSION (\d+\.\d+\.\d+)') { Fail 'CMakeLists.txt has no project(LoopMind VERSION x.y.z)' }
    return $Matches[1]
}

function Set-ProjectVersion([string]$v) {
    $path = Join-Path $script:RepoRoot 'CMakeLists.txt'
    $text = [IO.File]::ReadAllText($path)
    $text = [regex]::Replace($text, 'project\(LoopMind VERSION \d+\.\d+\.\d+', "project(LoopMind VERSION $v")
    [IO.File]::WriteAllText($path, $text)
}

function Compare-Version([string]$a, [string]$b) {
    return ([version]$a).CompareTo([version]$b)
}

function Get-UpdateTool {
    $exe = Join-Path $script:RepoRoot 'build\LoopMindUpdateTool_artefacts\Release\LoopMindUpdateTool.exe'
    if (-not (Test-Path $exe)) { Fail "LoopMindUpdateTool is not built ($exe). Run .\build.ps1 first." }
    return $exe
}

function Invoke-UpdateTool {
    $tool = Get-UpdateTool
    & $tool @args
    if ($LASTEXITCODE -ne 0) { Fail "LoopMindUpdateTool $($args[0]) failed" }
}

function Get-MakeNsis {
    $candidates = @()
    if ($env:LOOPMIND_MAKENSIS) { $candidates += $env:LOOPMIND_MAKENSIS }
    $onPath = Get-Command makensis -ErrorAction SilentlyContinue
    if ($onPath) { $candidates += $onPath.Source }
    $candidates += "${env:ProgramFiles(x86)}\NSIS\makensis.exe", "${env:ProgramFiles}\NSIS\makensis.exe",
                   "$env:LOCALAPPDATA\Programs\NSIS\makensis.exe", "$env:LOCALAPPDATA\NSIS\makensis.exe"
    # electron-builder's cached NSIS (MindSuite's toolchain) works without an install
    $cache = Join-Path $env:LOCALAPPDATA 'electron-builder\Cache'
    if (Test-Path $cache) {
        $candidates += Get-ChildItem $cache -Recurse -Filter makensis.exe -ErrorAction SilentlyContinue |
            Where-Object { $_.Directory.Name -eq 'Bin' } | Sort-Object FullName -Descending | ForEach-Object FullName
    }
    foreach ($c in $candidates) { if ($c -and (Test-Path $c)) { return $c } }
    return $null
}

function Get-PublishedFeed([string]$destination) {
    # Reads the live latest.json (if the feed release exists and gh can see it) so a release merges into
    # it instead of dropping the other platform's entry. Read-only; starts no Actions run.
    $gh = Get-Command gh -ErrorAction SilentlyContinue
    if (-not $gh) { Say 'gh not found: starting a new latest.json'; return $false }
    $tmp = Join-Path ([IO.Path]::GetTempPath()) ("loopmind-feed-" + [guid]::NewGuid())
    New-Item -ItemType Directory $tmp | Out-Null
    try {
        & gh release download $script:FeedTag --repo $script:Repo --pattern latest.json --dir $tmp 2>$null | Out-Null
        if ($LASTEXITCODE -eq 0 -and (Test-Path (Join-Path $tmp 'latest.json'))) {
            Copy-Item (Join-Path $tmp 'latest.json') $destination -Force
            Say "merging into the published feed ($script:FeedTag/latest.json)"
            return $true
        }
        Say "no published feed found on $script:FeedTag: starting a new latest.json"
        return $false
    } finally {
        Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
    }
}

function Write-Sha256Sums([string]$folder, [string[]]$files, [string]$name) {
    $lines = foreach ($f in $files) {
        $hash = (Get-FileHash -Algorithm SHA256 $f).Hash.ToLower()
        "$hash  $(Split-Path $f -Leaf)"
    }
    [IO.File]::WriteAllText((Join-Path $folder $name), (($lines -join "`n") + "`n"))
}

function Show-PublishCommands([string]$version, [string]$notes, [string[]]$assets, [string]$feed) {
    $assetList = ($assets | ForEach-Object { "`"$_`"" }) -join ' '
    Write-Host ''
    Write-Host 'Nothing was uploaded. To publish, run these (versioned release first, the feed LAST):' -ForegroundColor Cyan
    Write-Host ''
    Write-Host "  gh release view v$version --repo $script:Repo >`$null 2>&1; if (`$LASTEXITCODE -ne 0) { gh release create v$version --repo $script:Repo --title `"LoopMind $version`" --notes-file `"$notes`" --latest }"
    Write-Host "  gh release upload v$version --repo $script:Repo --clobber $assetList"
    Write-Host "  gh release view $script:FeedTag --repo $script:Repo >`$null 2>&1; if (`$LASTEXITCODE -ne 0) { gh release create $script:FeedTag --repo $script:Repo --prerelease --latest=false --title `"LoopMind update feed`" --notes `"The fixed feed LoopMind's updater reads. Do not delete or rename.`" }"
    Write-Host "  gh release upload $script:FeedTag --repo $script:Repo --clobber `"$feed`""
    Write-Host ''
    Write-Host 'The repo has no workflows, so none of this starts a GitHub Actions run. Installed copies see the update' -ForegroundColor Cyan
    Write-Host 'once the repo is public (until then the feed URL answers 404 and the updater stays silent).' -ForegroundColor Cyan
}
