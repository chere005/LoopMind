<#
  Cut a LoopMind Stack Windows release LOCALLY: build the plugin alone, run its tests, zip the VST3
  (LoopMind-Stack_<v>_Windows_x64.zip, with Install.txt), minisign signature, SHA256SUMS-windows.txt.
  Its own version (plugins\stack\CMakeLists.txt), notes (plugins\stack\docs\releases\<v>.md) and tag
  (stack-v<v>); the app is neither built nor bumped. Uploads NOTHING: it prints the gh commands.

    .\plugins\stack\tools\release-win.ps1 -Version 1.0.0 [-NotesFile <file>] [-SkipBuild] [-SkipChecks]
                                          [-Key <secret key>] [-OutDir <dir>] [-ChecksDir <dir>]

  The signature uses the same key as the app (tools\release\new-update-key.ps1) and needs
  LoopMindUpdateTool, which build.ps1 builds (build\LoopMindUpdateTool_artefacts).
  Output (plugins\stack\dist\ is git-ignored): dist\<v>\LoopMind-Stack_<v>_Windows_x64.zip(.minisig),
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
    Slug   = 'stack'
    Name   = 'LoopMind Stack'
    Target = 'LoopMindStack'
    Asset  = 'LoopMind-Stack'
    Tests  = '^StackPlugin$'
    InstallText = @'
LoopMind Stack {0} (VST3, Windows x64)

Copy "LoopMind Stack.vst3" to %LOCALAPPDATA%\Programs\Common\VST3 (per user, no admin)
or C:\Program Files\Common Files\VST3 (all users), then rescan plugins in your DAW.

Setup: Live on the guitar track, Loop on each loop track (or one on a summing bus),
Bus on the master. Instances in one project link: change a trim on one, the group follows.
'@
}
Invoke-PluginReleaseWin -Plugin $plugin -Version $Version -NotesFile $NotesFile -SkipBuild:$SkipBuild `
    -SkipChecks:$SkipChecks -Key $Key -OutDir $OutDir -ChecksDir $ChecksDir
