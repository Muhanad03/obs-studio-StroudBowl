# SPDX-License-Identifier: GPL-2.0-or-later
Unicode true
!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "x64.nsh"
Name "StroudBowl"
OutFile "${OUTPUT}"
InstallDir "$LOCALAPPDATA\Programs\StroudBowl"
RequestExecutionLevel user
SetCompressor /SOLID lzma
!define MUI_ICON "..\frontend\cmake\windows\obs-studio.ico"
!define MUI_UNICON "..\frontend\cmake\windows\obs-studio.ico"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "StroudBowl"
VIAddVersionKey "FileDescription" "StroudBowl Windows x64 Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "OBS Studio and StroudBowl contributors"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\StroudBowl"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
    ${IfNot} ${RunningX64}
        MessageBox MB_OK "StroudBowl requires 64-bit Windows."
        Abort
    ${EndIf}
FunctionEnd

Section "StroudBowl"
    SetOutPath "$INSTDIR"
    File /r "${STAGE}\payload\*"
    ${GetParameters} $0
    ClearErrors
    ${GetOptions} $0 "/PORTABLE" $1
    IfErrors register done
register:
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    SetOutPath "$INSTDIR\bin\64bit"
    CreateShortcut "$SMPROGRAMS\StroudBowl.lnk" "$INSTDIR\bin\64bit\obs64.exe" "--portable --disable-updater" "$INSTDIR\bin\64bit\obs64.exe" 0
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "StroudBowl"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\bin\64bit\obs64.exe"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '$\"$INSTDIR\Uninstall.exe$\"'
done:
SectionEnd

Section "Uninstall"
    Delete "$SMPROGRAMS\StroudBowl.lnk"
    DeleteRegKey HKCU "${UNINSTALL_KEY}"
    !include "${STAGE}\remove-files.nsh"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir "$INSTDIR"
SectionEnd
