# SPDX-License-Identifier: GPL-2.0-or-later
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version,
    [string]$MakeNsis = 'makensis.exe',
    [string]$Configuration = 'RelWithDebInfo'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$build = Join-Path $root 'build_stroudbowl'
if (!(Select-String -LiteralPath "$build/CMakeCache.txt" -Pattern '^STROUDBOWL_BUILD_TESTS:BOOL=(OFF|FALSE|0)$' -Quiet)) {
    throw 'Build the production configuration with STROUDBOWL_BUILD_TESTS=OFF before packaging.'
}
$runtime = (Resolve-Path "$build/rundir/$Configuration").Path
$release = New-Item -Force -ItemType Directory -Path "$build/releases"
$stage = New-Item -ItemType Directory -Path (Join-Path $release ([guid]::NewGuid().ToString('N')))
$payload = New-Item -ItemType Directory -Path "$stage/payload"
foreach ($dir in 'bin','core','data') {
    foreach ($item in (Get-ChildItem -LiteralPath "$runtime/$dir" -File -Recurse)) {
        if ($item.Extension -in '.pdb','.ilk' -or $item.Name -eq 'stroudbowl-loopback.exe') { continue }
        $target = Join-Path $payload $item.FullName.Substring($runtime.Length + 1)
        [void](New-Item -Force -ItemType Directory -Path (Split-Path $target))
        Copy-Item -LiteralPath $item.FullName -Destination $target
    }
}
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -version '[17,18)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$crt = Get-ChildItem "$vs/VC/Redist/MSVC/*/x64/Microsoft.VC143.CRT" -Directory |
    Where-Object { $_.Parent.Parent.Name -match '^\d+\.' } |
    Sort-Object { [version]$_.Parent.Parent.Name } -Descending | Select-Object -First 1
if (!$crt) { throw 'Visual C++ x64 redistributable files are missing.' }
Copy-Item "$crt/*.dll" -Destination "$payload/bin/64bit"
Copy-Item "$root/COPYING" -Destination "$payload/COPYING"
Copy-Item "$root/docs/stroudbowl.md" -Destination "$payload/SETUP.md"
$licenses = New-Item -ItemType Directory -Path "$payload/licenses"
foreach ($name in 'obs-deps','obs-deps-qt6') {
    $dependency = Get-ChildItem "$root/.deps" -Directory | Where-Object { $_.Name -match "^$name-\d{4}-.+-x64$" } |
        Sort-Object Name -Descending | Select-Object -First 1
    if (!$dependency) { throw "Could not find $name licenses." }
    Copy-Item -Recurse -LiteralPath "$dependency/licenses" -Destination "$licenses/$name"
}
[void](New-Item -ItemType File -Path "$payload/portable_mode")
foreach ($file in 'bin/64bit/obs64.exe','bin/64bit/tls/qschannelbackend.dll','core/stroud-bowl/stroud-bowl.dll') {
    if (!(Test-Path -LiteralPath "$payload/$file")) { throw "Missing runtime file: $file" }
}
# Remove only shipped files; user profiles are created separately under config/.
$remove = @(
    foreach ($f in (Get-ChildItem $payload -Recurse -File)) {
        $relative = $f.FullName.Substring($payload.FullName.Length + 1).Replace('$','$$')
        'Delete "$INSTDIR\' + $relative + '"'
    }
    foreach ($d in (Get-ChildItem $payload -Recurse -Directory | Sort-Object { $_.FullName.Length } -Descending)) {
        $relative = $d.FullName.Substring($payload.FullName.Length + 1).Replace('$','$$')
        'RMDir "$INSTDIR\' + $relative + '"'
    }
)
$remove | Set-Content "$stage/remove-files.nsh" -Encoding UTF8
$installer = Join-Path $release "StroudBowl-$Version-Windows-x64-Setup.exe"
& $MakeNsis /V2 "/DVERSION=$Version" "/DSTAGE=$stage" "/DOUTPUT=$installer" "$PSScriptRoot/stroudbowl-installer.nsi"
if ($LASTEXITCODE -ne 0) { throw "Installer compiler failed ($LASTEXITCODE)." }
Get-FileHash -LiteralPath $installer
