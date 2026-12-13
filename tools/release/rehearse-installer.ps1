<#
  Rehearse the Windows installer the way the updater runs it, without touching the real install:
  builds a REHEARSAL variant (its own Start-menu shortcut and Apps entry), installs it silently into
  a scratch folder while a fake "running LoopMind" holds the exe locked (the /UPDATE wait), checks
  the files, shortcut and uninstall entry, then uninstalls silently and checks that only the
  installed files went away (a settings file planted beside them stays).

    .\tools\release\rehearse-installer.ps1        (after .\build.ps1)
#>
. (Join-Path $PSScriptRoot 'ReleaseCommon.ps1')

$makensis = Get-MakeNsis
if (-not $makensis) { Fail 'NSIS (makensis.exe) not found (see release-win.ps1)' }
$artefacts = Join-Path $script:RepoRoot 'build\LoopMind_artefacts\Release'
if (-not (Test-Path (Join-Path $artefacts 'LoopMind.exe'))) { Fail 'build LoopMind first (.\build.ps1)' }

$work = Join-Path ([IO.Path]::GetTempPath()) ("loopmind-installer-rehearsal-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
$target = Join-Path $work 'Programs\LoopMind'
New-Item -ItemType Directory -Force $target | Out-Null
$setup = Join-Path $work 'LoopMind_rehearsal_x64-setup.exe'
$shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'LoopMind Installer Rehearsal.lnk'
$uninstKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\LoopMindInstallerRehearsal'
$failures = 0
function Check([bool]$ok, [string]$what) {
    if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what" -ForegroundColor Red; $script:failures++ }
}

try {
    & $makensis /V1 /DREHEARSAL "/DVERSION=$(Get-ProjectVersion)" "/DSOURCE_DIR=$artefacts" "/DOUTFILE=$setup" (Join-Path $script:RepoRoot 'installer\windows\LoopMind.nsi')
    if ($LASTEXITCODE -ne 0) { Fail 'makensis failed' }

    # an older copy that is "running": its exe is locked for writing for ~3 s
    Copy-Item (Join-Path $artefacts 'LoopMind.exe') (Join-Path $target 'LoopMind.exe')
    Set-Content (Join-Path $target 'user-file.txt') 'not the installer''s'
    $lock = [IO.File]::Open((Join-Path $target 'LoopMind.exe'), 'Open', 'Read', 'Read')
    $release = Start-Job -ScriptBlock { Start-Sleep -Seconds 3 }
    $started = Get-Date
    $proc = Start-Process -FilePath $setup -ArgumentList '/S', '/UPDATE', "/D=$target" -PassThru
    Wait-Job $release | Out-Null; Remove-Job $release
    $lock.Close()
    $proc.WaitForExit(90000) | Out-Null
    $waited = ((Get-Date) - $started).TotalSeconds
    Check ($proc.ExitCode -eq 0) "silent install exit code 0 (got $($proc.ExitCode))"
    Check ($waited -ge 3) ("waited for the running copy to let go ({0:N1} s)" -f $waited)
    Check ((Get-FileHash (Join-Path $target 'LoopMind.exe')).Hash -eq (Get-FileHash (Join-Path $artefacts 'LoopMind.exe')).Hash) 'LoopMind.exe installed'
    Check (Test-Path (Join-Path $target 'Licenses\ThirdPartyNotices.txt')) 'Licenses installed'
    Check ((Get-FileHash (Join-Path $target 'ConcertGrand.zip')).Hash -eq (Get-FileHash (Join-Path $script:RepoRoot 'assets\piano\ConcertGrand.zip')).Hash) 'Concert Grand samples installed'
    Check ((Get-FileHash (Join-Path $target 'Licenses\LoopMind.txt')).Hash -eq (Get-FileHash (Join-Path $script:RepoRoot 'LICENSE')).Hash) 'LoopMind license matches the source'
    Check (Test-Path (Join-Path $target 'Uninstall LoopMind.exe')) 'uninstaller (the updater''s eligibility mark)'
    Check (Test-Path $shortcut) 'Start-menu shortcut'
    Check ((Get-ItemProperty $uninstKey -ErrorAction SilentlyContinue).DisplayVersion -eq (Get-ProjectVersion)) 'Apps & features entry (HKCU)'

    $un = Start-Process -FilePath (Join-Path $target 'Uninstall LoopMind.exe') -ArgumentList '/S' -PassThru
    $un.WaitForExit(60000) | Out-Null
    # the NSIS uninstaller copies itself to %TEMP% and returns at once: wait for the files to go
    for ($i = 0; $i -lt 60 -and (Test-Path (Join-Path $target 'LoopMind.exe')); $i++) { Start-Sleep -Milliseconds 250 }
    Start-Sleep -Milliseconds 500
    Check (-not (Test-Path (Join-Path $target 'LoopMind.exe'))) 'uninstall removed LoopMind.exe'
    Check (-not (Test-Path (Join-Path $target 'ConcertGrand.zip'))) 'uninstall removed Concert Grand samples'
    Check (-not (Test-Path (Join-Path $target 'Licenses'))) 'uninstall removed Licenses'
    Check (-not (Test-Path $shortcut)) 'uninstall removed the shortcut'
    Check (-not (Test-Path $uninstKey)) 'uninstall removed the Apps entry'
    Check (Test-Path (Join-Path $target 'user-file.txt')) 'a file the installer did not put there stays'
} finally {
    if (Test-Path $shortcut) { Remove-Item $shortcut -Force }
    if (Test-Path $uninstKey) { Remove-Item $uninstKey -Force }
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
if ($failures -gt 0) { Fail "$failures installer check(s) failed" }
Say 'installer rehearsal passed'
