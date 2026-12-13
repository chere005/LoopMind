; LoopMind per-user Windows installer (NSIS 3). No admin rights: installs to
; %LOCALAPPDATA%\Programs\LoopMind, adds a Start-menu shortcut and an uninstaller (Apps & features,
; HKCU). Settings (%APPDATA%\LoopMind), projects and Documents\LoopMind are never touched, by the
; installer or the uninstaller.
;
;   makensis /DVERSION=0.6.0 /DSOURCE_DIR=<build\LoopMind_artefacts\Release> /DOUTFILE=<setup.exe>
;            [/DICON=<icon.ico>] installer\windows\LoopMind.nsi
;
; Command line of the built installer:
;   /S          silent
;   /UPDATE     the in-app updater started it: wait (up to 60 s) for LoopMind to quit first
;   /RELAUNCH   start LoopMind when done (the updater passes it, with /S and /UPDATE)
;
; Unsigned by decision (like MindSuite's Windows build): updates are protected by HTTPS, the SHA-512
; in the feed and the Ed25519 signature the app checks (docs/RELEASING.md).

Unicode true
!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"

!ifndef VERSION
  !error "pass /DVERSION=x.y.z"
!endif
!ifndef SOURCE_DIR
  !error "pass /DSOURCE_DIR=<folder holding LoopMind.exe and Licenses>"
!endif
!ifndef OUTFILE
  !define OUTFILE "LoopMind_${VERSION}_x64-setup.exe"
!endif

!define APP_NAME "LoopMind"
!define APP_EXE "LoopMind.exe"
!define UNINSTALLER "Uninstall LoopMind.exe"
!ifdef REHEARSAL
  ; tools\release\rehearse-installer.ps1: its own shortcut and Apps entry, so a rehearsal never
  ; touches the real install's
  !define SHORTCUT "LoopMind Installer Rehearsal"
  !define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\LoopMindInstallerRehearsal"
!else
  !define SHORTCUT "LoopMind"
  !define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\LoopMind"
!endif

Name "${APP_NAME}"
OutFile "${OUTFILE}"
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\LoopMind"
SetCompressor /SOLID lzma
ShowInstDetails nevershow
ShowUninstDetails nevershow
BrandingText "${APP_NAME} ${VERSION}"

VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "${APP_NAME}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "FileDescription" "${APP_NAME} installer"
VIAddVersionKey "LegalCopyright" "LoopMind"

!ifdef ICON
  !define MUI_ICON "${ICON}"
  !define MUI_UNICON "${ICON}"
!endif
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\${APP_EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Start LoopMind"
; AGPL section 9 allows running a copy without accepting the licence. No click-through condition.
!define MUI_PAGE_HEADER_TEXT "LoopMind license"
!define MUI_PAGE_HEADER_SUBTEXT "GNU Affero General Public License, version 3"
!define MUI_LICENSEPAGE_TEXT_TOP "LoopMind is free software. You may run it without accepting the license."
!define MUI_LICENSEPAGE_TEXT_BOTTOM "You can also read the license and third-party notices in About LoopMind."
!define MUI_LICENSEPAGE_BUTTON "&Install"
!insertmacro MUI_PAGE_LICENSE "${SOURCE_DIR}\Licenses\LoopMind.txt"
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Var Relaunch

Function .onInit
  SetShellVarContext current
  StrCpy $Relaunch 0
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/RELAUNCH" $R1
  ${IfNot} ${Errors}
    StrCpy $Relaunch 1
  ${EndIf}
FunctionEnd

; The updater quits LoopMind right after starting the installer: wait until LoopMind.exe can be
; replaced (an exe that is running cannot be opened for writing).
Function WaitForLoopMind
  StrCpy $R2 0
  ${DoWhile} ${FileExists} "$INSTDIR\${APP_EXE}"
    ClearErrors
    FileOpen $R3 "$INSTDIR\${APP_EXE}" a
    ${IfNot} ${Errors}
      FileClose $R3
      ${Break}
    ${EndIf}
    IntOp $R2 $R2 + 1
    ${If} $R2 >= 120
      ${If} ${Silent}
        SetErrorLevel 2
        Quit
      ${EndIf}
      MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "LoopMind is still running. Close it, then choose Retry." IDRETRY +2
      Quit
      StrCpy $R2 0
    ${EndIf}
    Sleep 500
  ${Loop}
FunctionEnd

Section "LoopMind"
  SetShellVarContext current
  Call WaitForLoopMind

  SetOverwrite on
  SetOutPath "$INSTDIR"
  File "${SOURCE_DIR}\${APP_EXE}"
  File "${SOURCE_DIR}\ConcertGrand.zip"
  RMDir /r "$INSTDIR\Licenses"
  SetOutPath "$INSTDIR\Licenses"
  File /r "${SOURCE_DIR}\Licenses\*.*"
  SetOutPath "$INSTDIR"

  WriteUninstaller "$INSTDIR\${UNINSTALLER}"
  CreateShortCut "$SMPROGRAMS\${SHORTCUT}.lnk" "$INSTDIR\${APP_EXE}"

  WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "LoopMind"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\${APP_EXE}"
  WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" '"$INSTDIR\${UNINSTALLER}"'
  WriteRegStr HKCU "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\${UNINSTALLER}" /S'
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKCU "${UNINST_KEY}" "EstimatedSize" "$0"

  ${If} $Relaunch == 1
    Exec '"$INSTDIR\${APP_EXE}"'
  ${EndIf}
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  Delete "$INSTDIR\${APP_EXE}"
  Delete "$INSTDIR\ConcertGrand.zip"
  RMDir /r "$INSTDIR\Licenses"
  Delete "$INSTDIR\${UNINSTALLER}"
  RMDir "$INSTDIR"
  Delete "$SMPROGRAMS\${SHORTCUT}.lnk"
  DeleteRegKey HKCU "${UNINST_KEY}"
  ; %APPDATA%\LoopMind (settings), %LOCALAPPDATA%\LoopMind (update downloads), projects and
  ; Documents\LoopMind belong to the user and stay.
SectionEnd
