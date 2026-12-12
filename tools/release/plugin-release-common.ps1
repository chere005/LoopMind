<#
  Shared by plugins\<name>\tools\release-win.ps1 (dot-sourced after ReleaseCommon.ps1). One plugin =
  its own version (project(<Target> VERSION x.y.z) in plugins\<name>\CMakeLists.txt), release notes
  (plugins\<name>\docs\releases\<v>.md), tag (<name>-v<v>) and assets. It never builds or bumps the
  app, and uploads NOTHING: it prints the gh commands.

  Invoke-PluginReleaseWin takes a hashtable:
    Slug         folder and tag prefix            'stack'   (tag stack-v1.0.0)
    Name         product and bundle name          'LoopMind Stack'
    Target       CMake target / artefacts dir     'LoopMindStack'
    Asset        zip file prefix                  'LoopMind-Stack'
    Tests        ctest names to run (regex)       '^StackPlugin$' (they live in LoopMindTests)
    InstallText  Install.txt contents (a here-string; {0} is the version)
#>

function Import-MsvcEnvironment {
    $vsRoot = $null
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $vsRoot = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    }
    if (-not $vsRoot) {
        foreach ($candidate in @(
            "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools",
            "${env:ProgramFiles}\Microsoft Visual Studio\2022\Community",
            "${env:ProgramFiles}\Microsoft Visual Studio\2022\Professional",
            "${env:ProgramFiles}\Microsoft Visual Studio\2022\Enterprise")) {
            if (Test-Path (Join-Path $candidate 'VC\Auxiliary\Build\vcvars64.bat')) { $vsRoot = $candidate; break }
        }
    }
    if (-not $vsRoot) { Fail 'Visual Studio 2022 / Build Tools with the C++ workload not found.' }
    $vcvars = Join-Path $vsRoot 'VC\Auxiliary\Build\vcvars64.bat'
    $cmakeDir = Join-Path $vsRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake'
    $cmake = Join-Path $cmakeDir 'CMake\bin\cmake.exe'
    $ctest = Join-Path $cmakeDir 'CMake\bin\ctest.exe'
    $ninja = Join-Path $cmakeDir 'Ninja\ninja.exe'
    if (-not (Test-Path $cmake)) { $cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source; $ctest = (Get-Command ctest -ErrorAction SilentlyContinue).Source }
    if (-not (Test-Path $ninja)) { $ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source }
    if (-not $cmake -or -not $ninja) { Fail 'cmake / ninja not found (install the "C++ CMake tools for Windows" component).' }
    Say "MSVC environment: $vcvars"
    $envDump = & cmd.exe /c "`"$vcvars`" >nul 2>&1 && set"
    if ($LASTEXITCODE -ne 0) { Fail 'vcvars64.bat failed' }
    foreach ($line in $envDump) {
        $i = $line.IndexOf('=')
        if ($i -gt 0) { Set-Item -Path ('env:' + $line.Substring(0, $i)) -Value $line.Substring($i + 1) }
    }
    return @{ Cmake = $cmake; Ctest = $ctest; Ninja = $ninja }
}

function Invoke-PluginReleaseWin {
    param(
        [Parameter(Mandatory = $true)][hashtable]$Plugin,
        [Parameter(Mandatory = $true)][string]$Version,
        [string]$NotesFile,
        [switch]$SkipBuild,
        [switch]$SkipChecks,
        [string]$Key,
        [string]$OutDir,
        [string]$ChecksDir
    )
    $root = $script:RepoRoot
    $pluginDir = Join-Path $root "plugins\$($Plugin.Slug)"

    # ---- version ---------------------------------------------------------------------------
    if (-not (Test-PlainVersion $Version)) { Fail "not a plain x.y.z version: $Version" }
    $cmakeText = Get-Content (Join-Path $pluginDir 'CMakeLists.txt') -Raw
    if ($cmakeText -notmatch ('project\(' + $Plugin.Target + ' VERSION (\d+\.\d+\.\d+)')) { Fail "plugins\$($Plugin.Slug)\CMakeLists.txt has no project($($Plugin.Target) VERSION x.y.z)" }
    $current = $Matches[1]
    if ($current -ne $Version) { Fail "plugins\$($Plugin.Slug)\CMakeLists.txt says $current, not $Version (bump it there and commit)" }
    if (-not (Test-Path $Key)) { Fail "no signing key at $Key (tools\release\new-update-key.ps1 creates one; the release machine keeps it)" }
    $dirty = git -C $root status --porcelain --untracked-files=no
    if ($dirty) { Say 'warning: the working tree has uncommitted changes; the release is built from them' }

    if (-not $OutDir) { $OutDir = Join-Path $pluginDir "dist\$Version" }
    New-Item -ItemType Directory -Force $OutDir | Out-Null
    $OutDir = (Resolve-Path $OutDir).Path
    if (-not $NotesFile) { $NotesFile = Join-Path $pluginDir "docs\releases\$Version.md" }
    if (-not (Test-Path $NotesFile)) { Fail "no $NotesFile (write the release notes first)" }

    # ---- build the plugin ALONE (its own build dir; the app is not built) ---------------------
    $tools = Import-MsvcEnvironment
    $build = Join-Path $pluginDir 'build'
    if (-not $SkipBuild) {
        & $tools.Cmake -S $pluginDir -B $build -G Ninja "-DCMAKE_MAKE_PROGRAM=$($tools.Ninja)" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl
        if ($LASTEXITCODE -ne 0) { Fail 'configure failed' }
        & $tools.Cmake --build $build
        if ($LASTEXITCODE -ne 0) { Fail 'build failed' }
    }
    $bundle = Join-Path $build "$($Plugin.Target)_artefacts\Release\VST3\$($Plugin.Name).vst3"
    if (-not (Test-Path $bundle)) { Fail "no $bundle" }
    $tag = "$($Plugin.Slug)-v$Version"
    $notices = Join-Path $build "Licenses\$tag.txt"
    if (-not (Test-Path -LiteralPath $notices -PathType Leaf) -or (Get-Item -LiteralPath $notices).Length -eq 0) {
        Fail "missing notices for $tag (rebuild without -SkipBuild)"
    }

    # ---- the plugin's tests (they live in LoopMindTests; the app and plugins are not built) ----
    if (-not $SkipChecks) {
        if (-not $ChecksDir) { $ChecksDir = Join-Path $root 'build-checks' }
        if (-not (Test-Path (Join-Path $ChecksDir 'CMakeCache.txt'))) {
            & $tools.Cmake -S $root -B $ChecksDir -G Ninja "-DCMAKE_MAKE_PROGRAM=$($tools.Ninja)" -DCMAKE_BUILD_TYPE=Release `
                -DLOOPMIND_BUILD_APP=OFF -DLOOPMIND_BUILD_STACK=OFF -DLOOPMIND_BUILD_UPDATE_TOOL=OFF -DLOOPMIND_BUILD_RENDER=OFF `
                -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl
            if ($LASTEXITCODE -ne 0) { Fail 'configure of the test build failed' }
        }
        & $tools.Cmake --build $ChecksDir --target LoopMindTests
        if ($LASTEXITCODE -ne 0) { Fail 'test build failed' }
        & $tools.Ctest --test-dir $ChecksDir --output-on-failure -C Release -R $Plugin.Tests
        if ($LASTEXITCODE -ne 0) { Fail 'plugin tests failed' }
    }

    # ---- zip: VST3 + Install.txt, entries named with '/' ----------------------------------------
    $stage = Join-Path $OutDir $Plugin.Name
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
    New-Item -ItemType Directory -Force $stage | Out-Null
    Copy-Item $bundle -Destination $stage -Recurse
    Copy-Item -LiteralPath (Join-Path $script:RepoRoot 'LICENSE') -Destination (Join-Path $stage 'LICENSE.txt')
    Copy-Item -LiteralPath $notices -Destination (Join-Path $stage 'ThirdPartyNotices.txt')
    $text = ([string]$Plugin.InstallText).Replace('{0}', $Version)
    [IO.File]::WriteAllText((Join-Path $stage 'Install.txt'), $text.Replace("`r`n", "`n").Replace("`n", "`r`n"))
    $zipPath = Join-Path $OutDir "$($Plugin.Asset)_${Version}_Windows_x64.zip"
    if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
    # PowerShell 5.1's Compress-Archive and .NET Framework's ZipFile write backslashes, which other
    # unzippers turn into one flat file name
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::Open($zipPath, [IO.Compression.ZipArchiveMode]::Create)
    try {
        $base = Split-Path $stage -Parent
        foreach ($f in Get-ChildItem $stage -Recurse -File) {
            $entry = $f.FullName.Substring($base.Length + 1).Replace([char]92, [char]47)
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $f.FullName, $entry, [IO.Compression.CompressionLevel]::Optimal) | Out-Null
        }
    } finally { $zip.Dispose() }

    # ---- minisign signature (LoopMindUpdateTool from the app build: build.ps1 builds it) --------
    Invoke-UpdateTool sign --key $Key --file $zipPath --version $Version | Out-Null
    Invoke-UpdateTool verify --file $zipPath --sig "$zipPath.minisig" --version $Version
    $assets = @($zipPath, "$zipPath.minisig")
    Write-Sha256Sums $OutDir $assets 'SHA256SUMS-windows.txt'
    Say "built $zipPath"

    # ---- publish commands ------------------------------------------------------------------------
    $all = ($assets + @(Join-Path $OutDir 'SHA256SUMS-windows.txt') | ForEach-Object { "`"$_`"" }) -join ' '
    Write-Host ''
    Write-Host "Nothing was uploaded. To publish (the plugin's own release; not the app's, and not marked Latest):" -ForegroundColor Cyan
    Write-Host ''
    Write-Host "  gh release view $tag --repo $script:Repo >`$null 2>&1; if (`$LASTEXITCODE -ne 0) { gh release create $tag --repo $script:Repo --title `"$($Plugin.Name) $Version`" --notes-file `"$NotesFile`" --latest=false }"
    Write-Host "  gh release upload $tag --repo $script:Repo --clobber $all"
    Write-Host ''
    Write-Host "The macOS zip comes from plugins/$($Plugin.Slug)/tools/release-mac.sh and goes to the same release." -ForegroundColor Cyan
    Write-Host 'The repo has no workflows, so none of this starts a GitHub Actions run.' -ForegroundColor Cyan
}
