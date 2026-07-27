!ifndef APP_VERSION
  !define APP_VERSION "0.1.0"
!endif
!ifndef APP_VERSION_RESOURCE
  !define APP_VERSION_RESOURCE "0.1.0.0"
!endif
!ifndef PROJECT_ROOT
  !define PROJECT_ROOT ".."
!endif

Name "Throne ${APP_VERSION}"
Caption "Throne ${APP_VERSION} Setup"
OutFile "${PROJECT_ROOT}\ThroneSetup.exe"
VIProductVersion "${APP_VERSION_RESOURCE}"
VIAddVersionKey "ProductName" "Throne"
VIAddVersionKey "ProductVersion" "${APP_VERSION}"
VIAddVersionKey "FileVersion" "${APP_VERSION}"
VIAddVersionKey "FileDescription" "Throne Installer"

; 1. NEVER ask for UAC on launch
RequestExecutionLevel user 

SetCompressor /SOLID /FINAL lzma
SetCompressorDictSize 64

!include MUI2.nsh
!include nsDialogs.nsh
!include LogicLib.nsh
!include FileFunc.nsh
!include WinVer.nsh
!include x64.nsh

!define MUI_ICON "${PROJECT_ROOT}\res\Throne.ico"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE "Welcome to Throne Installer"
!define MUI_WELCOMEPAGE_TEXT "This wizard will guide you through the installation of Throne."
!define MUI_FINISHPAGE_RUN "$INSTDIR\Throne.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Launch Throne"
!addplugindir "${PROJECT_ROOT}\script\"

; This is the Windows constant used to draw the UAC Shield on a button
!ifndef BCM_SETSHIELD
  !define BCM_SETSHIELD 0x160C
!endif

Var RadioAllUsers
Var RadioJustMe
Var IsAllUsers
Var SkipPages
Var UninstPath
Var IsUpdate      ; /UPDATE was passed: reuse the recorded install dir, ask nothing
Var RestartApp    ; /RESTART was passed: relaunch Throne when the install finishes

; =====================================
; PAGE SEQUENCE
; =====================================
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipPageCheck
!insertmacro MUI_PAGE_WELCOME

; Custom pages do not use MUI_PAGE_CUSTOMFUNCTION_PRE.
; The skip logic is handled directly inside InstallModePageCreate.
Page custom InstallModePageCreate InstallModePageLeave

!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipPageCheck
!define MUI_PAGE_CUSTOMFUNCTION_SHOW DirectoryShow
!define MUI_PAGE_CUSTOMFUNCTION_LEAVE DirectoryLeave
!insertmacro MUI_PAGE_DIRECTORY

!insertmacro MUI_PAGE_INSTFILES

; Skipped on an /UPDATE run: there is nothing to confirm, and .onInstSuccess already
; relaunches the app when /RESTART was requested (otherwise both would launch it).
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipPageCheck
!insertmacro MUI_PAGE_FINISH

; Uninstaller pages
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

UninstallText "This will uninstall Throne. Do you wish to continue?"
UninstallIcon "${PROJECT_ROOT}\res\ThroneDel.ico"

; =====================================
; INIT & SEAMLESS RESTART LOGIC
; =====================================
Function .onInit
  StrCpy $IsUpdate "0"
  StrCpy $RestartApp "0"

  ${GetParameters} $R0

  ; /RESTART: relaunch the app once the new files are in place (used by self-update)
  ClearErrors
  ${GetOptions} $R0 "/RESTART" $R2
  ${IfNot} ${Errors}
    StrCpy $RestartApp "1"
  ${EndIf}

  ; Check if this is the elevated restart
  ClearErrors
  ${GetOptions} $R0 "/ELEVATED" $R1

  ${IfNot} ${Errors}
    ; We are the elevated process! Skip the UI pages and set context to All Users
    StrCpy $SkipPages 1
    StrCpy $IsAllUsers "1"

    ; Read the chosen installation path from the temporary registry key
    ReadRegStr $INSTDIR HKCU "Software\Throne" "TempSetupPath"
    DeleteRegValue HKCU "Software\Throne" "TempSetupPath" ; Clean it up immediately

    SetShellVarContext all
    Return
  ${EndIf}

  ; Normal launch. Default to "Just Me" (Current User)
  StrCpy $IsAllUsers "0"
  StrCpy $INSTDIR "$LOCALAPPDATA\Throne"
  SetShellVarContext current

  ; /UPDATE (or any silent run): upgrade whatever is already installed, in place, with no
  ; questions. Without this an update would fall back to the default directory and leave a
  ; second copy behind, which is why upgrading used to mean uninstalling first.
  ClearErrors
  ${GetOptions} $R0 "/UPDATE" $R1
  ${IfNot} ${Errors}
    StrCpy $IsUpdate "1"
  ${EndIf}
  ClearErrors
  ${If} ${Silent}
    StrCpy $IsUpdate "1"
  ${EndIf}

  ${If} $IsUpdate == "1"
    ; Prefer a per-machine install; fall back to the per-user one.
    ReadRegStr $0 HKLM "Software\Throne" "InstallPath"
    ${If} $0 != ""
      StrCpy $INSTDIR $0
      StrCpy $IsAllUsers "1"
      SetShellVarContext all
    ${Else}
      ReadRegStr $0 HKCU "Software\Throne" "InstallPath"
      ${If} $0 != ""
        StrCpy $INSTDIR $0
        StrCpy $IsAllUsers "0"
        SetShellVarContext current
      ${EndIf}
    ${EndIf}
    StrCpy $SkipPages 1

    ; A per-machine directory needs elevation. Re-launch through UAC keeping the flags;
    ; in silent mode this is the only prompt the user can ever see.
    ${If} $IsAllUsers == "1"
      UserInfo::GetAccountType
      Pop $1
      ${If} $1 != "Admin"
        ${If} ${Silent}
          ; A truly unattended update must not pop UAC. Give up quietly; the app relaunches
          ; itself (see .onInstFailed / the caller) and will retry on the next check.
          SetErrorLevel 1
          Quit
        ${EndIf}
        WriteRegStr HKCU "Software\Throne" "TempSetupPath" "$INSTDIR"
        ${If} $RestartApp == "1"
          ExecShell "runas" "$EXEPATH" "/ELEVATED /S /RESTART"
        ${Else}
          ExecShell "runas" "$EXEPATH" "/ELEVATED /S"
        ${EndIf}
        Quit
      ${EndIf}
    ${EndIf}
  ${EndIf}
FunctionEnd

; Launch the freshly installed build when the self-updater asked for it. Runs after the
; install section on both the silent and the visible path.
Function .onInstSuccess
  ${If} $RestartApp == "1"
    Exec '"$INSTDIR\Throne.exe"'
  ${EndIf}
FunctionEnd

; The app shuts itself down before handing over, so a failed install would otherwise leave the
; machine with no proxy and nothing running until the next interactive logon. Put whatever is
; still on disk back up - a working old version beats no version.
Function .onInstFailed
  ${If} $RestartApp == "1"
    IfFileExists "$INSTDIR\Throne.exe" 0 +2
      Exec '"$INSTDIR\Throne.exe"'
  ${EndIf}
FunctionEnd

Function SkipPageCheck
  ${If} $SkipPages == 1
    Abort ; Skipping this page because we are already elevated and ready to install
  ${EndIf}
FunctionEnd

; =====================================
; CUSTOM JUST ME / ALL USERS PAGE
; =====================================
Function InstallModePageCreate
  ${If} $SkipPages == 1
    Abort ; Skip this page if elevated
  ${EndIf}

  !insertmacro MUI_HEADER_TEXT "Installation Options" "Choose who can use this application."
  nsDialogs::Create 1018
  Pop $0

  ${NSD_CreateLabel} 0 0 100% 24u "Please select whether you wish to make this software available to all users or just yourself."
  Pop $0

  ${NSD_CreateRadioButton} 10u 30u 100% 12u "Install for anyone using this computer"
  Pop $RadioAllUsers

  ${NSD_CreateRadioButton} 10u 50u 100% 12u "Install just for me"
  Pop $RadioJustMe

  ${If} $IsAllUsers == "1"
    SendMessage $RadioAllUsers ${BM_SETCHECK} ${BST_CHECKED} 0
  ${Else}
    SendMessage $RadioJustMe ${BM_SETCHECK} ${BST_CHECKED} 0
  ${EndIf}

  nsDialogs::Show
FunctionEnd

Function InstallModePageLeave
  ${NSD_GetState} $RadioAllUsers $0
  ${If} $0 == ${BST_CHECKED}
    StrCpy $IsAllUsers "1"
    StrCpy $INSTDIR "$PROGRAMFILES64\Throne"
  ${Else}
    StrCpy $IsAllUsers "0"
    StrCpy $INSTDIR "$LOCALAPPDATA\Throne"
  ${EndIf}
FunctionEnd

; =====================================
; DIRECTORY PAGE & UAC SHIELD
; =====================================
Function DirectoryShow
  ; Target the "Next" (Install) button
  GetDlgItem $0 $HWNDPARENT 1

  ${If} $IsAllUsers == "1"
    SendMessage $0 ${BCM_SETSHIELD} 0 1 ; Draw Shield
  ${Else}
    SendMessage $0 ${BCM_SETSHIELD} 0 0 ; Remove Shield
  ${EndIf}
FunctionEnd

Function DirectoryLeave
  ${If} $IsAllUsers == "1"
    ; --- ALL USERS LOGIC ---
    UserInfo::GetAccountType
    Pop $0
    ${If} $0 != "Admin"
      ; Write the chosen path safely to the registry for the elevated process to grab
      WriteRegStr HKCU "Software\Throne" "TempSetupPath" "$INSTDIR"

      ; Trigger UAC and silently launch the elevated installer
      ExecShell "runas" "$EXEPATH" "/ELEVATED"
      Quit ; Close the unelevated window
    ${EndIf}
    SetShellVarContext all

  ${Else}
    ; --- JUST ME LOGIC ---
    ; Verify they aren't trying to install to an Admin folder without Admin rights
    ClearErrors
    CreateDirectory "$INSTDIR"
    IfErrors AccessDenied

    GetTempFileName $0 "$INSTDIR"
    FileOpen $1 $0 w
    FileWrite $1 "test"
    FileClose $1
    IfErrors AccessDenied

    Delete $0
    SetShellVarContext current
    Goto DoneCheck

    AccessDenied:
      MessageBox MB_OK|MB_ICONSTOP "You do not have permission to install to '$INSTDIR'.$\n$\nPlease choose a different folder, or select 'Install for anyone using this computer'."
      Abort ; Forces them to stay on the Directory page

    DoneCheck:
  ${EndIf}
FunctionEnd

; Bounded on purpose: the original loop retried forever, so a process that refuses to die
; (AV lock, hung handle) would hang an unattended /S update with no window and no way out.
!macro AbortOnRunningApp EXEName
  Push $R1
  StrCpy $R1 0
  killModule:
  FindProcDLL::FindProc ${EXEName}
  Pop $R0
  IntCmp $R0 1 0 notRunning
    IntOp $R1 $R1 + 1
    IntCmp $R1 10 0 0 giveUp
    FindProcDLL::KillProc ${EXEName}
    Sleep 1000
    Goto killModule
  giveUp:
    DetailPrint "Could not stop ${EXEName} after 10 attempts."
    Abort "Could not stop a running Throne process. Close it and run the installer again."
  notRunning:
  Pop $R1
!macroend

; =====================================
; INSTALLATION
; =====================================
Section "Install"
  SetOutPath "$INSTDIR"
  SetOverwrite on

  ; Both binaries have to be released before they can be overwritten in place, and the
  ; core outlives a hard kill of the GUI, so stop it explicitly too.
  !insertmacro AbortOnRunningApp "$INSTDIR\Throne.exe"
  !insertmacro AbortOnRunningApp "$INSTDIR\ThroneCore.exe"

  ${IfNot} ${IsNativeAMD64}
    Abort "This installer supports Windows x64 only."
  ${EndIf}
  File /oname=libcronet.dll "${PROJECT_ROOT}\deployment\windows-amd64\libcronet.dll"
  File /oname=ThroneCore.exe "${PROJECT_ROOT}\deployment\windows-amd64\ThroneCore.exe"
  File /oname=Throne.exe "${PROJECT_ROOT}\deployment\windows-amd64\Throne.exe"
  File /oname=updater.exe "${PROJECT_ROOT}\deployment\windows-amd64\updater.exe"
  SetOutPath "$INSTDIR\rulesets"
  File "${PROJECT_ROOT}\deployment\windows-amd64\rulesets\*.srs"
  SetOutPath "$INSTDIR"

  ${If} $IsAllUsers == "1"
    SetShellVarContext all
  ${Else}
    SetShellVarContext current
  ${EndIf}
  CreateDirectory "$DESKTOP"
  CreateDirectory "$SMPROGRAMS\Throne"
  Delete "$SMPROGRAMS\Throne.lnk"
  CreateShortcut "$DESKTOP\Throne.lnk" "$INSTDIR\Throne.exe" "" "$INSTDIR\Throne.exe" 0
  CreateShortcut "$SMPROGRAMS\Throne\Throne.lnk" "$INSTDIR\Throne.exe" "" "$INSTDIR\Throne.exe" 0

  WriteRegStr SHCTX "Software\Throne" "InstallPath" "$INSTDIR"
  WriteRegStr SHCTX "Software\Microsoft\Windows\CurrentVersion\Uninstall\Throne" "DisplayName" "Throne ${APP_VERSION}"
  WriteRegStr SHCTX "Software\Microsoft\Windows\CurrentVersion\Uninstall\Throne" "DisplayVersion" "${APP_VERSION}"
  WriteRegStr SHCTX "Software\Microsoft\Windows\CurrentVersion\Uninstall\Throne" "UninstallString" "$INSTDIR\uninstall.exe"
  WriteRegStr SHCTX "Software\Microsoft\Windows\CurrentVersion\Uninstall\Throne" "InstallLocation" "$INSTDIR"
  WriteRegDWORD SHCTX "Software\Microsoft\Windows\CurrentVersion\Uninstall\Throne" "NoModify" 1
  WriteRegDWORD SHCTX "Software\Microsoft\Windows\CurrentVersion\Uninstall\Throne" "NoRepair" 1
  WriteUninstaller "uninstall.exe"
SectionEnd

; =====================================
; UNINSTALLER
; =====================================
Function un.onInit
  ClearErrors

  ; Grab the folder passed via command-line (if we elevated), otherwise use standard folder
  ${GetParameters} $R0
  ${GetOptions} $R0 "/UINSTDIR=" $R1

  ${If} $R1 != ""
    StrCpy $UninstPath $R1
  ${Else}
    StrCpy $UninstPath $INSTDIR
  ${EndIf}

  ; Read the Admin registry to see if THIS specific folder belongs to an Admin installation
  ReadRegStr $0 HKLM "Software\Throne" "InstallPath"

  ${If} $0 == $UninstPath
    ; --- IT IS AN ALL USERS INSTALL ---
    SetShellVarContext all
    UserInfo::GetAccountType
    Pop $1
    ${If} $1 != "Admin"
       MessageBox MB_YESNO|MB_ICONEXCLAMATION "Uninstalling Throne for all users requires Administrator privileges.$\n$\nDo you want to elevate?" IDNO Stay
       ; Elevate via UAC and explicitly pass the real folder path in quotes!
       ExecShell "runas" "$EXEPATH" '/UINSTDIR="$UninstPath"'
       Quit
    Stay:
       Abort
    ${EndIf}
  ${Else}
    ; --- IT IS A JUST ME INSTALL (OR ORPHANED) ---
    SetShellVarContext current
  ${EndIf}

  ; Force $INSTDIR to the true path so %TEMP% executions don't delete themselves!
  StrCpy $INSTDIR $UninstPath
FunctionEnd

Section "Uninstall"
  !insertmacro AbortOnRunningApp "$INSTDIR\Throne.exe"
  !insertmacro AbortOnRunningApp "$INSTDIR\ThroneCore.exe"

  ; Safety net for fail-closed mode: if the app was killed rather than closed, the WinINet
  ; proxy can still point at its (now gone) local inbound, which would leave the machine with
  ; no working HTTP at all. Release it before the binaries disappear.
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Internet Settings" "ProxyEnable" 0
  DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Internet Settings" "ProxyServer"
  ; Tell WinINet to re-read the settings (INTERNET_OPTION_SETTINGS_CHANGED = 39, REFRESH = 37)
  System::Call 'wininet::InternetSetOptionW(i 0, i 39, i 0, i 0)'
  System::Call 'wininet::InternetSetOptionW(i 0, i 37, i 0, i 0)'

  Delete "$SMPROGRAMS\Throne\Throne.lnk"
  Delete "$SMPROGRAMS\Throne.lnk"
  Delete "$DESKTOP\Throne.lnk"
  RMDir "$SMPROGRAMS\Throne"

  RMDir /r "$INSTDIR"

  ; Clean up registry!
  DeleteRegKey SHCTX "Software\Microsoft\Windows\CurrentVersion\Uninstall\Throne"
  DeleteRegKey SHCTX "Software\Throne"
SectionEnd
