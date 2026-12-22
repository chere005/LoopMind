<#
  Cut a LoopMind Pedalboard Windows release LOCALLY: build the plugin alone, run its tests, zip the VST3
  (LoopMind-Pedalboard_<v>_Windows_x64.zip, with Install.txt), minisign signature, SHA256SUMS-windows.txt.
  Its own version (plugins\pedalboard\CMakeLists.txt), notes (plugins\pedalboard\docs\releases\<v>.md) and tag
  (pedalboard-v<v>); the app is neither built nor bumped. Uploads NOTHING: it prints the gh commands.

    .\plugins\pedalboard\tools\release-win.ps1 -Version 1.0.0 [-NotesFile <file>] [-SkipBuild] [-SkipChecks]
                                          [-Key <secret key>] [-OutDir <dir>] [-ChecksDir <dir>]

  The signature uses the same key as the app (tools\release\new-update-key.ps1) and needs
  LoopMindUpdateTool, which build.ps1 builds (build\LoopMindUpdateTool_artefacts).
  Output (plugins\pedalboard\dist\ is git-ignored): dist\<v>\LoopMind-Pedalboard_<v>_Windows_x64.zip(.minisig),
  SHA256SUMS-windows.txt.
#>
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$NotesFile,
    [switch]$SkipBuild,
    [switch]$SkipChecks,
    [string]$Key = (Join-Path $env:USERPROFILE '.loopmind\update-key\loopmind-update.key'),
    [string]$OutDir,
    [string]$ChecksDir
)
$releaseDir = Join-Path $PSScriptRoot '..\..\..\tools\release'
. (Join-Path $releaseDir 'ReleaseCommon.ps1')
. (Join-Path $releaseDir 'plugin-release-common.ps1')

$plugin = @{
    Slug   = 'pedalboard'
    Name   = 'LoopMind Pedalboard'
    Target = 'LoopMindPedalboard'
    Asset  = 'LoopMind-Pedalboard'
    Tests  = '^Pedalboard(Mapping|Presets|Live|FbvPort|Realtime)$'
    InstallText = @'
LoopMind Pedalboard {0} (VST3, Windows x64)

Copy "LoopMind Pedalboard.vst3" to %LOCALAPPDATA%\Programs\Common\VST3 (per user, no admin)
or C:\Program Files\Common Files\VST3 (all users), then rescan plugins in your DAW.

Setup: put it on the guitar track. Windows gives the FBV's MIDI port to one program at a time, so
route the FBV to the plugin in your DAW (host MIDI); the editor's "Listen to the FBV directly" is off
by default here. Instances in one project link: the live one answers the board. Choose your own NAM
capture in its window: none is bundled.
'@
}
Invoke-PluginReleaseWin -Plugin $plugin -Version $Version -NotesFile $NotesFile -SkipBuild:$SkipBuild `
    -SkipChecks:$SkipChecks -Key $Key -OutDir $OutDir -ChecksDir $ChecksDir
