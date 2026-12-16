; NSIS installer of video-compare Mod by Rafmib. Built by scripts/Publish-Release.ps1, which passes:
;   /DVERSION=<release version>      for example 20261123-mod.1
;   /DVI_VERSION=<a.b.c.d>           numeric form of it for the file properties
;   /DSTAGE=<folder>                 the files to install (executables, DLLs, LICENSE.md, README.md, licenses\); no marker files
;   /DICON_FILE=<icon.ico>           icon of the setup and uninstall programs
;   /DOUTFILE=<setup.exe>            the file to write
; Per user: no administrator rights, nothing is written outside the user's profile.

Unicode true
RequestExecutionLevel user
SetCompressor /SOLID lzma

!ifndef VERSION
  !error "Pass /DVERSION=<version>"
!endif
!ifndef VI_VERSION
  !define VI_VERSION "0.0.0.0"
!endif
!ifndef STAGE
  !error "Pass /DSTAGE=<folder with the files to install>"
!endif
!ifndef OUTFILE
  !define OUTFILE "video-compare-${VERSION}-win64-setup.exe"
!endif

!define APP_NAME "video-compare Mod by Rafmib"
!define PUBLISHER "Rafmib"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoCompareMod"
!define CLASSES_KEY "Software\Classes"
; The folder of the settings file (see src/settings_store.cpp), below %APPDATA%.
!define SETTINGS_FOLDER "video-compare"

Name "${APP_NAME}"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\video-compare"
InstallDirRegKey HKCU "${UNINSTALL_KEY}" "InstallLocation"
BrandingText "${APP_NAME} ${VERSION}"

VIProductVersion "${VI_VERSION}"
VIAddVersionKey "ProductName" "${APP_NAME}"
VIAddVersionKey "CompanyName" "${PUBLISHER}"
VIAddVersionKey "FileDescription" "${APP_NAME} setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "Copyright (c) 2018-2026 Jon Frydensbjerg, the video-compare community"

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "FileFunc.nsh"
!include "nsDialogs.nsh"

!insertmacro GetSize

!define MUI_ICON "${ICON_FILE}"
!define MUI_UNICON "${ICON_FILE}"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_NOREBOOTSUPPORT

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${STAGE}\LICENSE.md"
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
UninstPage custom un.SettingsPageCreate un.SettingsPageLeave
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

; ------------------------------------------------------------------------------------------------------------------------------------
; Install

Section "video-compare (required)" SecMain
  SectionIn RO
  SetOutPath "$INSTDIR"
  File /r "${STAGE}\*.*"

  ; The marker that tells the built-in updater this copy was installed by the setup program.
  FileOpen $0 "$INSTDIR\installed.txt" w
  FileWrite $0 "Installed by the ${APP_NAME} setup program, version ${VERSION}.$\r$\nThe built-in updater acts only on folders that hold this file (or portable.txt).$\r$\n"
  FileClose $0

  WriteUninstaller "$INSTDIR\uninstall.exe"
  ; Started without files, the launcher asks for the videos in a file dialog; the icon is the one of video-compare.exe.
  CreateShortCut "$SMPROGRAMS\${APP_NAME}.lnk" "$INSTDIR\video-compare-shell.exe" "" "$INSTDIR\video-compare.exe" 0

  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "${PUBLISHER}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\video-compare.exe"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "EstimatedSize" $0
SectionEnd

; The "Add to the Explorer context menu" option is not offered here: the Register button of the settings dialog (Windows integration tab)
; writes the menu for the copy that runs, and the uninstaller below removes it.
Section /o "Desktop shortcut" SecDesktop
  CreateShortCut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\video-compare-shell.exe" "" "$INSTDIR\video-compare.exe" 0
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} "The program, the FFmpeg and SDL libraries, the licenses and a Start menu shortcut."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} "Adds a shortcut to the desktop."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

; ------------------------------------------------------------------------------------------------------------------------------------
; Uninstall

Var RemoveSettingsBox
Var RemoveSettings

Function un.SettingsPageCreate
  !insertmacro MUI_HEADER_TEXT "Settings" "Choose what to do with your settings."
  nsDialogs::Create 1018
  Pop $0
  ${NSD_CreateLabel} 0 0 100% 36u "Your settings file (${SETTINGS_FOLDER}\settings.ini in your AppData folder) is kept by default, so a later installation finds it again."
  Pop $0
  ${NSD_CreateCheckbox} 0 44u 100% 12u "Remove my settings"
  Pop $RemoveSettingsBox
  ${NSD_SetState} $RemoveSettingsBox ${BST_UNCHECKED}
  nsDialogs::Show
FunctionEnd

Function un.SettingsPageLeave
  ${NSD_GetState} $RemoveSettingsBox $RemoveSettings
FunctionEnd

; Pops a registry key path below HKCU and deletes the key when it has neither subkeys nor values.
Function un.DeleteKeyIfEmpty
  Exch $R0
  Push $R1
  ClearErrors
  EnumRegKey $R1 HKCU "$R0" 0
  ${IfNot} ${Errors}
    Goto done
  ${EndIf}
  ClearErrors
  EnumRegValue $R1 HKCU "$R0" 0
  ${IfNot} ${Errors}
    Goto done
  ${EndIf}
  DeleteRegKey HKCU "$R0"
  done:
  Pop $R1
  Pop $R0
FunctionEnd

; Pops the Icon value of a key of the Explorer menu and pushes 1 when it names the video-compare.exe of this installation (or is empty),
; 0 when it names another copy (the menu then belongs to that copy and stays).
Function un.IsOurIcon
  Exch $R0
  Push $R1
  Push $R2
  ${If} $R0 == ""
    StrCpy $R0 1
    Goto done
  ${EndIf}
  StrCpy $R1 '"$INSTDIR\video-compare.exe"'
  StrLen $R2 $R1
  StrCpy $R0 $R0 $R2
  ${If} $R0 == $R1
    StrCpy $R0 1
  ${Else}
    StrCpy $R0 0
  ${EndIf}
  done:
  Pop $R2
  Pop $R1
  Exch $R0
FunctionEnd

; Pops a file extension (".mkv"): deletes every VideoCompareMod* key below SystemFileAssociations\<ext>\shell that belongs to this
; installation, then the parent keys the registration created when they are empty again.
Function un.RemoveExtensionKeys
  Exch $R0
  Push $R1
  Push $R2
  Push $R3
  Push $R4
  StrCpy $R1 0
  StrCpy $R4 0
  ${Do}
    ClearErrors
    EnumRegKey $R2 HKCU "${CLASSES_KEY}\SystemFileAssociations\$R0\shell" $R1
    ${If} ${Errors}
      ${Break}
    ${EndIf}
    StrCpy $R3 $R2 15
    ${If} $R3 == "VideoCompareMod"
      ReadRegStr $R3 HKCU "${CLASSES_KEY}\SystemFileAssociations\$R0\shell\$R2" "Icon"
      Push $R3
      Call un.IsOurIcon
      Pop $R3
      ${If} $R3 == 1
        DeleteRegKey HKCU "${CLASSES_KEY}\SystemFileAssociations\$R0\shell\$R2"
        StrCpy $R4 1
      ${Else}
        IntOp $R1 $R1 + 1
      ${EndIf}
    ${Else}
      IntOp $R1 $R1 + 1
    ${EndIf}
  ${Loop}
  ${If} $R4 == 1
    Push "${CLASSES_KEY}\SystemFileAssociations\$R0\shell"
    Call un.DeleteKeyIfEmpty
    Push "${CLASSES_KEY}\SystemFileAssociations\$R0"
    Call un.DeleteKeyIfEmpty
  ${EndIf}
  Pop $R4
  Pop $R3
  Pop $R2
  Pop $R1
  Pop $R0
FunctionEnd

!macro VC_EXT ext
  Push "${ext}"
  Call un.RemoveExtensionKeys
!macroend

; Removes this program's Explorer context menu without calling the program. The extension list must equal explorer_all_extensions() of
; src/explorer_extensions.h; scripts/Publish-Release.ps1 checks that.
Function un.RemoveExplorerMenu
  ; EXTENSIONS-BEGIN
  !insertmacro VC_EXT ".mkv"
  !insertmacro VC_EXT ".mp4"
  !insertmacro VC_EXT ".m2ts"
  !insertmacro VC_EXT ".ts"
  !insertmacro VC_EXT ".mov"
  !insertmacro VC_EXT ".webm"
  !insertmacro VC_EXT ".hevc"
  !insertmacro VC_EXT ".avi"
  !insertmacro VC_EXT ".h264"
  !insertmacro VC_EXT ".y4m"
  ; EXTENSIONS-END

  ; The submenu key holds the entries once; it is ours when its first entry names this installation.
  StrCpy $R5 "${CLASSES_KEY}\VideoCompareMod.Menu"
  ClearErrors
  EnumRegKey $R6 HKCU "$R5\shell" 0
  ${If} ${Errors}
    StrCpy $R7 ""
  ${Else}
    ReadRegStr $R7 HKCU "$R5\shell\$R6" "Icon"
  ${EndIf}
  Push $R7
  Call un.IsOurIcon
  Pop $R7
  ${If} $R7 == 1
    DeleteRegKey HKCU "$R5"
  ${EndIf}
  Push "${CLASSES_KEY}\SystemFileAssociations"
  Call un.DeleteKeyIfEmpty
  ; Tell the Explorer that the menu changed (SHCNE_ASSOCCHANGED).
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
FunctionEnd

Section "Uninstall"
  ; Only a folder this setup program installed into is cleaned: the marker file must be there.
  ${IfNot} ${FileExists} "$INSTDIR\installed.txt"
    MessageBox MB_OK|MB_ICONSTOP "$INSTDIR\installed.txt was not found: this folder was not created by the ${APP_NAME} setup program, nothing was removed."
    Abort
  ${EndIf}

  Call un.RemoveExplorerMenu

  Delete "$SMPROGRAMS\${APP_NAME}.lnk"
  Delete "$DESKTOP\${APP_NAME}.lnk"

  ; The installation folder holds only what the setup program and the updater put there (executables, libraries, the *.old files and the
  ; staging folder of an update, licenses, markers). RMDir without /r at the end keeps the folder when something else is in it.
  Delete "$INSTDIR\*.exe"
  Delete "$INSTDIR\*.dll"
  Delete "$INSTDIR\*.old"
  Delete "$INSTDIR\LICENSE.md"
  Delete "$INSTDIR\README.md"
  Delete "$INSTDIR\installed.txt"
  RMDir /r "$INSTDIR\licenses"
  RMDir /r "$INSTDIR\update-staging"
  RMDir "$INSTDIR"

  RMDir /r "$TEMP\video-compare-explorer"
  ${If} $RemoveSettings == ${BST_CHECKED}
    RMDir /r "$APPDATA\${SETTINGS_FOLDER}"
  ${EndIf}

  DeleteRegKey HKCU "${UNINSTALL_KEY}"
SectionEnd
