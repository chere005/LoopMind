<#
  Create LoopMind's update signing key (once). The secret key goes OUTSIDE the repository:
      %USERPROFILE%\.loopmind\update-key\loopmind-update.key   (unencrypted minisign format; back it up privately)
      %USERPROFILE%\.loopmind\update-key\loopmind-update.pub
  and the public key line is printed for src/update/UpdateKey.h (-Embed writes it there).

  Refuses to overwrite an existing key: replacing it strands every installed copy, which only
  trusts the key compiled into it (docs/RELEASING.md, "Rotating the key").

    .\tools\release\new-update-key.ps1 [-KeyDir <folder>] [-Embed]
#>
param(
    [string]$KeyDir = (Join-Path $env:USERPROFILE '.loopmind\update-key'),
    [switch]$Embed
)
. (Join-Path $PSScriptRoot 'ReleaseCommon.ps1')

$keyDirFull = [IO.Path]::GetFullPath($KeyDir)
if ($keyDirFull.StartsWith($script:RepoRoot, [StringComparison]::OrdinalIgnoreCase)) {
    Fail "the key must live outside the repository ($keyDirFull is inside $script:RepoRoot)"
}

$out = & (Get-UpdateTool) keygen --out-dir $keyDirFull
if ($LASTEXITCODE -ne 0) { Fail 'keygen refused (see above)' }
$out | ForEach-Object { Write-Host $_ }
$line = ($out | Where-Object { $_ -like 'UpdateKey.h line: *' }) -replace '^UpdateKey.h line: ', ''

if ($Embed) {
    $header = Join-Path $script:RepoRoot 'src\update\UpdateKey.h'
    $text = [IO.File]::ReadAllText($header)
    $text = [regex]::Replace($text, 'kUpdatePublicKey = "[^"]*"', "kUpdatePublicKey = `"$line`"")
    [IO.File]::WriteAllText($header, $text)
    Say "embedded in src/update/UpdateKey.h; rebuild, then commit that file (never the .key)"
} else {
    Say "paste into src/update/UpdateKey.h: $line"
}
Say "back up $keyDirFull privately (password manager / offline): without it no update can be signed for installed copies"
