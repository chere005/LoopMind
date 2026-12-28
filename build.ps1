<#
  LoopMind - Windows build script (no admin rights needed).

  Loads the MSVC x64 environment (vcvars64.bat), configures with CMake + Ninja,
  builds Release and runs the engine tests with ctest.

  Usage:
    .\build.ps1                 # configure (first run downloads JUCE), build, test
    .\build.ps1 -Clean          # wipe build\ first
    .\build.ps1 -SkipTests
    .\build.ps1 -Config Debug
    .\build.ps1 -TestsOnly      # build only the test runner (no GUI app)
#>
param(
    [switch]$Clean,
    [switch]$SkipTests,
    [switch]$TestsOnly,
    [ValidateSet('Release', 'Debug', 'RelWithDebInfo')][string]$Config = 'Release'
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$buildDir = Join-Path $root 'build'

# ---- locate Visual Studio / Build Tools ------------------------------------------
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
if (-not $vsRoot) { throw 'Visual Studio 2022 / Build Tools with the C++ workload not found.' }

$vcvars = Join-Path $vsRoot 'VC\Auxiliary\Build\vcvars64.bat'
$cmakeDir = Join-Path $vsRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$cmake = Join-Path $cmakeDir 'CMake\bin\cmake.exe'
$ctest = Join-Path $cmakeDir 'CMake\bin\ctest.exe'
$ninja = Join-Path $cmakeDir 'Ninja\ninja.exe'
if (-not (Test-Path $cmake)) { $cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source; $ctest = (Get-Command ctest -ErrorAction SilentlyContinue).Source }
if (-not (Test-Path $ninja)) { $ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source }
if (-not $cmake -or -not $ninja) { throw 'cmake / ninja not found (install the "C++ CMake tools for Windows" component).' }

# ---- import the vcvars64 environment into this PowerShell session ---------------
Write-Host "Using MSVC environment from $vcvars"
$envDump = & cmd.exe /c "`"$vcvars`" >nul 2>&1 && set"
if ($LASTEXITCODE -ne 0) { throw 'vcvars64.bat failed' }
foreach ($line in $envDump) {
    $i = $line.IndexOf('=')
    if ($i -gt 0) { Set-Item -Path ("env:" + $line.Substring(0, $i)) -Value $line.Substring($i + 1) }
}

if ($Clean -and (Test-Path $buildDir)) { Remove-Item -Recurse -Force $buildDir }

# ---- configure ------------------------------------------------------------------
# Builds from before 3.1 have LOOPMIND_STEMS=OFF cached. Enable it on upgrade too.
$appFlag = if ($TestsOnly) { 'OFF' } else { 'ON' }
& $cmake -S $root -B $buildDir -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_BUILD_TYPE=$Config" `
    "-DLOOPMIND_BUILD_APP=$appFlag" `
    -DLOOPMIND_STEMS=ON `
    -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed' }

# ---- build ----------------------------------------------------------------------
& $cmake --build $buildDir --config $Config
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }

# ---- test -----------------------------------------------------------------------
if (-not $SkipTests) {
    & $ctest --test-dir $buildDir --output-on-failure -C $Config
    if ($LASTEXITCODE -ne 0) { throw 'Tests failed' }
    Get-Content "$buildDir\Testing\Temporary\LastTest.log" | Where-Object { $_ -like 'SKIPPED *' }   # why a timing test was skipped
}

$exe = Join-Path $buildDir "LoopMind_artefacts\$Config\LoopMind.exe"
if (Test-Path $exe) { Write-Host "`nApp: $exe" -ForegroundColor Green }
Write-Host 'Done.' -ForegroundColor Green
