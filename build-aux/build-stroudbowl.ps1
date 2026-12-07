param(
    [switch]$Tests,
    [switch]$Browser,
    [ValidateSet('RelWithDebInfo', 'Release', 'Debug')]
    [string]$Configuration = 'RelWithDebInfo'
)
$ErrorActionPreference = 'Stop'
$taskRepo = Split-Path $PSScriptRoot -Parent
$taskVswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $taskVswhere)) { throw 'Visual Studio Installer / vswhere was not found.' }
$taskVs = & $taskVswhere -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $taskVs) { throw 'Install Visual Studio 2022 Desktop development with C++ (MSVC v143).' }
$taskVs = @($taskVs)[0]
$taskCmake = & $taskVswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.CMake.Project -find 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$taskCmake = @($taskCmake)[0]
if (-not $taskCmake) { $taskCmake = (Get-Command cmake -ErrorAction Stop).Source }
Push-Location $taskRepo
try {
    & git submodule update --init --recursive
    if ($LASTEXITCODE -ne 0) { throw 'Could not initialize OBS submodules.' }
    $taskArgs = @('--preset', 'windows-x64', '-G', 'Visual Studio 17 2022', '-B', 'build_stroudbowl',
        "-DCMAKE_GENERATOR_INSTANCE=$taskVs", '-DOBS_VERSION_OVERRIDE=33.0.0-StroudBowl',
        "-DSTROUDBOWL_BUILD_TESTS=$($Tests.IsPresent.ToString().ToUpperInvariant())",
        "-DENABLE_BROWSER=$($Browser.IsPresent.ToString().ToUpperInvariant())",
        '-DENABLE_AJA=OFF', '-DENABLE_DECKLINK=OFF', '-DENABLE_VLC=OFF',
        '-DENABLE_SCRIPTING=OFF', '-DENABLE_WEBRTC=OFF', '-DENABLE_VST=OFF', '-DENABLE_VST3=OFF')
    & $taskCmake @taskArgs
    if ($LASTEXITCODE -ne 0) { throw 'OBS configuration failed.' }
    & $taskCmake --build build_stroudbowl --config $Configuration --parallel 6
    if ($LASTEXITCODE -ne 0) { throw 'OBS build failed.' }
    Write-Host "Built: $taskRepo\build_stroudbowl\rundir\$Configuration\bin\64bit\obs64.exe"
} finally { Pop-Location }

