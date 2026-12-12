; 智录 GyanisScribe 的 Windows 安装器（NSIS 3）
;
; 由 scripts/WindowsPackage.ps1 调用：它先把绿色包备好（windeployqt 的 Qt 运行时、随包的 ffmpeg
; 与识别语言包、许可文本），再用 -DGyanisScribeVersion / -DGyanisScribeStage 两个 -D 传进来。
; 版本号不在这里写死——真源是 CMakeLists.txt 的 project(... VERSION)，两处各写一份迟早会对不上。
;
; 手工跑法（调试用）：
;   makensis -DGyanisScribeVersion=0.1.0 -DGyanisScribeStage=dist\stage packaging\GyanisScribe.nsi

Unicode true
!include "MUI2.nsh"
; FileFunc.nsh 提供 ${GetSize}：卸载登记里的占用要按安装后的实际大小现算，不能拿包体大小凑
!include "FileFunc.nsh"

!ifndef GyanisScribeVersion
  !error "要用 -DGyanisScribeVersion=<版本>，取自 project(... VERSION)"
!endif
!ifndef GyanisScribeStage
  !define GyanisScribeStage "dist\stage"
!endif

Name "智录 GyanisScribe ${GyanisScribeVersion}"
OutFile "..\dist\GyanisScribe-${GyanisScribeVersion}-win64.exe"
InstallDir "$PROGRAMFILES64\GyanisScribe"
InstallDirRegKey HKLM "Software\Gyanis\GyanisScribe" "InstallDir"
RequestExecutionLevel admin
SetCompressor /SOLID lzma

!define MUI_ABORTWARNING
!ifndef GyanisScribeIco
  ; 安装包图标要的是 .ico 资源：-DGyanisScribeIco 由 scripts/WindowsPackage.ps1 传入。
!else
  !define MUI_ICON "${GyanisScribeIco}"
  !define MUI_UNICON "${GyanisScribeIco}"
!endif

!insertmacro MUI_PAGE_WELCOME
; 许可页要给用户看的是本程序自己的许可协议（随包那份 LICENSE.txt），不是第三方清单——
; 清单也随包发（licenses/ 与 docs/ThirdPartyLicenses.md），但接受协议这一步针对的是前者。
!insertmacro MUI_PAGE_LICENSE "${GyanisScribeStage}\LICENSE.txt"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN "$INSTDIR\GyanisScribe.exe"
!define MUI_FINISHPAGE_RUN_TEXT "立即启动智录"
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "SimpChinese"

Section "智录主程序" SecMain
  SectionIn RO
  SetOutPath "$INSTDIR"
  File /r "${GyanisScribeStage}\*.*"

  WriteRegStr HKLM "Software\Gyanis\GyanisScribe" "InstallDir" "$INSTDIR"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "DisplayName" "智录 GyanisScribe"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "DisplayVersion" "${GyanisScribeVersion}"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "Publisher" "Gyanis"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "UninstallString" "$INSTDIR\Uninstaller.exe"
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "NoModify" 1
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "NoRepair" 1

  ; 「设置 → 应用」里那一行还缺图标、占用与主页：不写 DisplayIcon 就没有图标，
  ; 不写 EstimatedSize 就不显示占用，不写 URLInfoAbout 点不出主页。图标直接取 exe 自己的资源，
  ; 占用由 ${GetSize} 在安装时按实际文件算（/S=0K 返回单位 KB 的低 32 位）
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "DisplayIcon" "$INSTDIR\GyanisScribe.exe"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "URLInfoAbout" "https://github.com/Gyanis9/GyanisScribe"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "InstallLocation" "$INSTDIR"
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "EstimatedSize" $0

  CreateDirectory "$SMPROGRAMS\智录"
  CreateShortCut "$SMPROGRAMS\智录\智录.lnk" "$INSTDIR\GyanisScribe.exe"
  CreateShortCut "$SMPROGRAMS\智录\卸载智录.lnk" "$INSTDIR\Uninstaller.exe"
  CreateShortCut "$DESKTOP\智录.lnk" "$INSTDIR\GyanisScribe.exe"

  ; WriteUninstaller 只能写在安装段里（写在卸载段会被 makensis 直接拒：
  ; "WriteUninstaller only valid from install"）；文件名要与注册表 UninstallString 指的一致
  WriteUninstaller "$INSTDIR\Uninstaller.exe"
SectionEnd

Section "Uninstall"
  RMDir /r "$INSTDIR"
  Delete "$SMPROGRAMS\智录\智录.lnk"
  Delete "$SMPROGRAMS\智录\卸载智录.lnk"
  RMDir "$SMPROGRAMS\智录"
  Delete "$DESKTOP\智录.lnk"
  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe"
  DeleteRegKey HKLM "Software\Gyanis\GyanisScribe"
SectionEnd
