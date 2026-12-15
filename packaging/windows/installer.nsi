; Glitch IDE NSIS Installer Script
Unicode True
!include "LogicLib.nsh"
!include "MUI2.nsh"

Name "Glitch IDE"
OutFile "..\..\dist\Glitch-IDE-Setup-x86_64.exe"
InstallDir "$PROGRAMFILES64\GlitchIDE"
InstallDirRegKey HKLM "Software\GlitchIDE" "Install_Dir"
RequestExecutionLevel admin
SetCompressor /SOLID lzma

!define MUI_ICON "glitch-ide.ico"
!define MUI_UNICON "glitch-ide.ico"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\glitch-ide.exe"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "Russian"
!insertmacro MUI_LANGUAGE "English"

Section "Glitch IDE" SecMain
  SectionIn RO
  SetOutPath "$INSTDIR"

  File "glitch-ide.exe"
  File "glitch-ide.png"
  File "SDL3.dll"
  File "SDL3_ttf.dll"
  File "libgcc_s_seh-1.dll"
  File "libstdc++-6.dll"
  File "libwinpthread-1.dll"
  File "README.md"
  SetOutPath "$INSTDIR\notices"
  File /r "notices\*.*"

  SetOutPath "$INSTDIR\fonts"
  File /r "fonts\*.*"

  SetOutPath "$INSTDIR\targets"
  File /r "targets\*.*"

  SetOutPath "$INSTDIR\templates"
  File /r "templates\*.*"

  SetOutPath "$INSTDIR\tools"
  File /r "tools\*.*"

  SetOutPath "$INSTDIR"
  WriteRegStr HKLM "Software\GlitchIDE" "Install_Dir" "$INSTDIR"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GlitchIDE" "DisplayName" "Glitch IDE"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GlitchIDE" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GlitchIDE" "DisplayIcon" '"$INSTDIR\glitch-ide.exe"'
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GlitchIDE" "Publisher" "GlitchIDE"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GlitchIDE" "DisplayVersion" "0.3.0"
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GlitchIDE" "NoModify" 1
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GlitchIDE" "NoRepair" 1
  WriteUninstaller "$INSTDIR\uninstall.exe"

  CreateDirectory "$SMPROGRAMS\Glitch IDE"
  CreateShortcut "$SMPROGRAMS\Glitch IDE\Glitch IDE.lnk" "$INSTDIR\glitch-ide.exe" "" "$INSTDIR\glitch-ide.exe" 0
  CreateShortcut "$SMPROGRAMS\Glitch IDE\Uninstall.lnk" "$INSTDIR\uninstall.exe" "" "$INSTDIR\uninstall.exe" 0
  CreateShortcut "$DESKTOP\Glitch IDE.lnk" "$INSTDIR\glitch-ide.exe" "" "$INSTDIR\glitch-ide.exe" 0
SectionEnd

Section "Uninstall"
  Delete "$INSTDIR\glitch-ide.exe"
  Delete "$INSTDIR\glitch-ide.png"
  Delete "$INSTDIR\SDL3.dll"
  Delete "$INSTDIR\SDL3_ttf.dll"
  Delete "$INSTDIR\libgcc_s_seh-1.dll"
  Delete "$INSTDIR\libstdc++-6.dll"
  Delete "$INSTDIR\libwinpthread-1.dll"
  Delete "$INSTDIR\README.md"
  Delete "$INSTDIR\uninstall.exe"

  RMDir /r "$INSTDIR\notices"
  RMDir /r "$INSTDIR\fonts"
  RMDir /r "$INSTDIR\targets"
  RMDir /r "$INSTDIR\templates"
  RMDir /r "$INSTDIR\tools"
  RMDir "$INSTDIR"

  Delete "$SMPROGRAMS\Glitch IDE\Glitch IDE.lnk"
  Delete "$SMPROGRAMS\Glitch IDE\Uninstall.lnk"
  RMDir "$SMPROGRAMS\Glitch IDE"
  Delete "$DESKTOP\Glitch IDE.lnk"

  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GlitchIDE"
  DeleteRegKey HKLM "Software\GlitchIDE"
SectionEnd
