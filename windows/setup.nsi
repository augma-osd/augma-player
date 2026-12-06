Unicode true
RequestExecutionLevel admin
Name "Augma Player"
OutFile "../dist/Augma-Player-Setup-x64.exe"
InstallDir "$PROGRAMFILES64\Augma Player"
!include "MUI2.nsh"
!include "LogicLib.nsh"
!insertmacro MUI_PAGE_WELCOME
!define MUI_COMPONENTSPAGE_NODESC
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN "$INSTDIR\augma-player-ui.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Launch Augma Player"
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
!macro Association EXT
  WriteRegStr HKLM "Software\Augma Player\Capabilities\FileAssociations" ".${EXT}" "AugmaPlayer.Media"
  WriteRegNone HKLM "Software\Classes\.${EXT}\OpenWithProgids" "AugmaPlayer.Media" ""
!macroend
!macro CloseRunning TAG ACTION
  InitPluginsDir
  File /oname=$PLUGINSDIR\running-helper.exe "..\build\running-helper.exe"
  ExecWait '$\"$PLUGINSDIR\running-helper.exe$\" check $\"$INSTDIR$\"' $0
  ${If} $0 == 1
    MessageBox MB_YESNO|MB_ICONQUESTION "Augma Player is running from this installation. Close it and continue?" IDYES close_running_${TAG}
    Abort
close_running_${TAG}:
    ExecWait '$\"$PLUGINSDIR\running-helper.exe$\" close $\"$INSTDIR$\"' $0
    ${If} $0 != 0
      MessageBox MB_OK|MB_ICONSTOP "Could not close Augma Player. ${ACTION} cancelled."
      Abort
    ${EndIf}
  ${ElseIf} $0 != 0
    MessageBox MB_OK|MB_ICONSTOP "Could not check running Augma Player processes. ${ACTION} cancelled."
    Abort
  ${EndIf}
!macroend
Section "Augma Player (required)"
  SectionIn RO
  SetRegView 64
  SetShellVarContext all
  !insertmacro CloseRunning install Installation
  SetOutPath "$INSTDIR"
  File /x register-openwith.ps1 "..\dist\windows\*"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateDirectory "$SMPROGRAMS\Augma Player"
  CreateShortcut "$SMPROGRAMS\Augma Player\Augma Player.lnk" "$INSTDIR\augma-player-ui.exe"
  CreateShortcut "$SMPROGRAMS\Augma Player\Uninstall.lnk" "$INSTDIR\Uninstall.exe"
  WriteRegStr HKLM "Software\Augma Player" "InstallDir" "$INSTDIR"
  DeleteRegKey HKLM "Software\Augma Player\Capabilities\FileAssociations"
  DeleteRegValue HKLM "Software\Classes\.mmts\OpenWithProgids" "AugmaPlayer.Media"
  DeleteRegValue HKLM "Software\Classes\.tlv\OpenWithProgids" "AugmaPlayer.Media"
  DeleteRegValue HKLM "Software\Classes\.m2ts\OpenWithProgids" "AugmaPlayer.Media"
  DeleteRegValue HKLM "Software\Classes\.ts\OpenWithProgids" "AugmaPlayer.Media"
  WriteRegStr HKLM "Software\Augma Player\Capabilities" "ApplicationName" "Augma Player"
  WriteRegStr HKLM "Software\Augma Player\Capabilities" "ApplicationDescription" "Augma Player broadcast recordings"
  WriteRegStr HKLM "Software\RegisteredApplications" "Augma Player" "Software\Augma Player\Capabilities"
  WriteRegStr HKLM "Software\Classes\AugmaPlayer.Media" "" "Augma Player media"
  WriteRegStr HKLM "Software\Classes\AugmaPlayer.Media\shell\open\command" "" '$\"$INSTDIR\augma-player-ui.exe$\" $\"%1$\"'
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Augma Player" "DisplayName" "Augma Player"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Augma Player" "UninstallString" '$\"$INSTDIR\Uninstall.exe$\"'
SectionEnd
SectionGroup "Register as an available Open with option"
Section ".mmts"
  SetRegView 64
  !insertmacro Association "mmts"
SectionEnd
Section ".tlv"
  SetRegView 64
  !insertmacro Association "tlv"
SectionEnd
Section ".m2ts"
  SetRegView 64
  !insertmacro Association "m2ts"
SectionEnd
Section /o ".ts"
  SetRegView 64
  !insertmacro Association "ts"
SectionEnd
SectionGroupEnd
Section "Uninstall"
  SetRegView 64
  SetShellVarContext all
  !insertmacro CloseRunning uninstall Uninstallation
  DeleteRegValue HKLM "Software\Classes\.mmts\OpenWithProgids" "AugmaPlayer.Media"
  DeleteRegValue HKLM "Software\Classes\.tlv\OpenWithProgids" "AugmaPlayer.Media"
  DeleteRegValue HKLM "Software\Classes\.m2ts\OpenWithProgids" "AugmaPlayer.Media"
  DeleteRegValue HKLM "Software\Classes\.ts\OpenWithProgids" "AugmaPlayer.Media"
  DeleteRegValue HKLM "Software\RegisteredApplications" "Augma Player"
  DeleteRegKey HKLM "Software\Classes\AugmaPlayer.Media"
  DeleteRegKey HKLM "Software\Augma Player"
  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\Augma Player"
  Delete "$SMPROGRAMS\Augma Player\Augma Player.lnk"
  Delete "$SMPROGRAMS\Augma Player\Uninstall.lnk"
  RMDir "$SMPROGRAMS\Augma Player"
  Delete "$INSTDIR\augma-player.exe"
  Delete "$INSTDIR\augma-player-ui.exe"
  Delete "$INSTDIR\tlvdemux.exe"
  Delete "$INSTDIR\libfltk-1.4.dll"
  Delete "$INSTDIR\SDL2.dll"
  Delete "$INSTDIR\libmcfgthread-2.dll"
  Delete "$INSTDIR\augma-recorded-seek.lua"
  Delete "$INSTDIR\libgcc_s_seh-1.dll"
  Delete "$INSTDIR\libmpv-2.dll"
  Delete "$INSTDIR\libstdc++-6.dll"
  Delete "$INSTDIR\libwinpthread-1.dll"
  Delete "$INSTDIR\vulkan-1.dll"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
