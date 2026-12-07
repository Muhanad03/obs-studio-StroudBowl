param(
    [ValidateSet('RelWithDebInfo', 'Release', 'Debug')]
    [string]$Configuration = 'RelWithDebInfo'
)
$ErrorActionPreference = 'Stop'
$taskRepo = Split-Path $PSScriptRoot -Parent
$taskExe = Join-Path $taskRepo "build_stroudbowl\rundir\$Configuration\bin\64bit\obs64.exe"
if (-not (Test-Path -LiteralPath $taskExe)) { throw 'Build StroudBowl first using build-stroudbowl.ps1.' }
# Run as the foreground application so its controls are available to the operator.
Push-Location (Split-Path $taskExe)
try { & $taskExe --portable --disable-updater } finally { Pop-Location }

