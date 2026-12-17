; 智录 GyanisScribe Windows 安装脚本（NSIS 3）
;
; 由 scripts/WindowsPackage.ps1 调用：staging 已放好 Qt 运行时、插件与 ffmpeg。
; 版本由 project(... VERSION) 经 -DGyanisScribeVersion 传入，stage 由 -DGyanisScribeStage 传入。
; stage 目录必须带 install-manifest.txt（打包脚本生成，逐行列出安装文件）。
;
; 安全边界（R5）：
;   - 安装和卸载都先校验 $INSTDIR：非空、X:\ 绝对路径、以 \GyanisScribe 结尾、
;     不含 .. / 通配符 / 多余冒号，且不落在 Windows / System32 / SysWOW64 / TEMP 内。
;     不使用 InstallDirRegKey：安装目录不从注册表继承，避免被改写后引导写入/删除别的目录。
;   - 安装和卸载都先检查 GyanisScribe.exe 与 ffmpeg.exe 进程，在运行或无法确认则中止。
;   - 卸载只按安装清单删除文件，然后只删除变空的目录；清单之外的未知文件保留。
;   - 升级时先保存旧清单，覆盖完成后删除旧清单里有、新清单里没有的文件（清理废弃 DLL）。
;
Unicode true
!include "MUI2.nsh"
!include "LogicLib.nsh"
; FileFunc.nsh 提供 ${GetSize}（卸载页登记占用空间）与 ${GetParent}（清理空目录）
!include "FileFunc.nsh"

!ifndef GyanisScribeVersion
  !error "要求 -DGyanisScribeVersion=<版本>，取自 project(... VERSION)"
!endif
!ifndef GyanisScribeStage
  !define GyanisScribeStage "dist\stage"
!endif

Name "智录 GyanisScribe ${GyanisScribeVersion}"
OutFile "..\dist\GyanisScribe-${GyanisScribeVersion}-win64.exe"
InstallDir "$PROGRAMFILES64\GyanisScribe"
RequestExecutionLevel admin
SetCompressor /SOLID lzma

; ---------------------------------------------------------------------------
; 共享校验宏：入参 $INSTDIR，输出 $R9（空串=通过，否则为中文原因）
; 破坏 $R1..$R8。通过时把 $INSTDIR 规范化为去掉末尾反斜杠的形式。
; ---------------------------------------------------------------------------
!macro ValidateInstallDir
  StrCpy $R9 ""
  StrCpy $R7 $INSTDIR
  ; 去掉末尾多余的反斜杠
  ${Do}
    StrCpy $R2 $R7 1 -1
    ${If} $R2 S== "\"
      StrCpy $R7 $R7 -1
    ${Else}
      ${Break}
    ${EndIf}
  ${Loop}
  StrCpy $R1 $R7
  ${If} $R1 == ""
    StrCpy $R9 "安装目录为空"
  ${ElseIf} $R1 ${Contains} "/"
    StrCpy $R9 "安装目录包含正斜杠"
  ${ElseIf} $R1 ${Contains} ".."
    StrCpy $R9 "安装目录包含 .. 路径"
  ${ElseIf} $R1 ${Contains} "*"
    StrCpy $R9 "安装目录包含通配符"
  ${ElseIf} $R1 ${Contains} "?"
    StrCpy $R9 "安装目录包含通配符"
  ${Else}
    StrCpy $R2 $R1 1       ; 盘符
    StrCpy $R3 $R1 1 1     ; 冒号
    StrCpy $R4 $R1 1 2     ; 反斜杠
    StrCpy $R5 $R1 12 -12  ; 末级目录名
    StrCpy $R6 $R1 1 -13   ; 末级目录前的分隔符
    ${If} $R2 == ""
      StrCpy $R9 "安装目录为空"
    ${ElseIf} $R3 S!= ":"
      StrCpy $R9 "安装目录不是 X:\... 形式的绝对路径"
    ${ElseIf} $R4 S!= "\"
      StrCpy $R9 "安装目录不是 X:\... 形式的绝对路径"
    ${ElseIf} $R5 S!= "GyanisScribe"
      StrCpy $R9 "安装目录必须以 \GyanisScribe 结尾"
    ${ElseIf} $R6 S!= "\"
      StrCpy $R9 "安装目录必须以 \GyanisScribe 结尾"
    ${Else}
      StrCpy $R5 $R1 "" 2   ; 去掉盘符后不得再出现冒号
      ${If} $R5 ${Contains} ":"
        StrCpy $R9 "安装目录包含多余的冒号"
      ${Else}
        StrCpy $R8 $R1 -14  ; 父目录（去掉末尾 \GyanisScribe）
        ; 去掉父目录末尾的反斜杠
        ${Do}
          StrCpy $R2 $R8 1 -1
          ${If} $R2 S== "\"
            StrCpy $R8 $R8 -1
          ${Else}
            ${Break}
          ${EndIf}
        ${Loop}
        ; 规范化 TEMP（去掉末尾反斜杠）后比较
        StrCpy $R3 $TEMP
        ${Do}
          StrCpy $R2 $R3 1 -1
          ${If} $R2 S== "\"
            StrCpy $R3 $R3 -1
          ${Else}
            ${Break}
          ${EndIf}
        ${Loop}
        ${If} $R8 == "$WINDIR"
          StrCpy $R9 "安装目录位于 Windows 目录内"
        ${ElseIf} $R8 ${StartsWith} "$WINDIR\"
          StrCpy $R9 "安装目录位于 Windows 目录树内"
        ${ElseIf} $R8 == "$SYSDIR"
          StrCpy $R9 "安装目录不能直接位于系统目录"
        ${ElseIf} $R8 == "$R3"
          StrCpy $R9 "安装目录不能直接位于临时目录"
        ${ElseIf} $R8 ${StartsWith} "$R3\"
          StrCpy $R9 "安装目录不能位于临时目录内"
        ${ElseIf} $R8 ${Contains} "\System32"
          StrCpy $R9 "安装目录不能位于 System32 目录树内"
        ${ElseIf} $R8 ${Contains} "\SysWOW64"
          StrCpy $R9 "安装目录不能位于 SysWOW64 目录树内"
        ${EndIf}
      ${EndIf}
    ${EndIf}
  ${EndIf}
  ${If} $R9 == ""
    StrCpy $INSTDIR $R7
  ${EndIf}
!macroend

; ---------------------------------------------------------------------------
; 共享校验宏：检查 GyanisScribe.exe 与 ffmpeg.exe 是否在运行。
; 输出 $R9（空串=可继续，否则为中文原因）。tasklist 查不到时报错而不是放行。
; ---------------------------------------------------------------------------
!macro EnsureProcessesStopped
  StrCpy $R9 ""
  ClearErrors
  nsExec::ExecToStack '"$SYSDIR\tasklist.exe" /FI "IMAGENAME eq GyanisScribe.exe" /NH /FO CSV'
  Pop $R1
  Pop $R2
  ${If} $R1 != "0"
    StrCpy $R9 "无法确认 GyanisScribe.exe 是否在运行（tasklist 返回 $R1）"
  ${ElseIf} $R2 ${Contains} '"GyanisScribe.exe"'
    StrCpy $R9 "GyanisScribe.exe 正在运行"
  ${EndIf}
  ${If} $R9 == ""
    ClearErrors
    nsExec::ExecToStack '"$SYSDIR\tasklist.exe" /FI "IMAGENAME eq ffmpeg.exe" /NH /FO CSV'
    Pop $R1
    Pop $R2
    ${If} $R1 != "0"
      StrCpy $R9 "无法确认 ffmpeg.exe 是否在运行（tasklist 返回 $R1）"
    ${ElseIf} $R2 ${Contains} '"ffmpeg.exe"'
      StrCpy $R9 "ffmpeg.exe 正在运行（录屏或转码尚未结束）"
    ${EndIf}
  ${EndIf}
!macroend

; ---------------------------------------------------------------------------
; 共享校验宏：清单条目（$R1）是否安全。输出 $R5 = "ok" / "bad"。
; 只接受相对路径：不得以反斜杠开头，不得含 .. : * ? /。破坏 $R2。
; ---------------------------------------------------------------------------
!macro IsSafeManifestEntry
  StrCpy $R5 "ok"
  ${If} $R1 == ""
    StrCpy $R5 "bad"
  ${ElseIf} $R1 ${Contains} ".."
    StrCpy $R5 "bad"
  ${ElseIf} $R1 ${Contains} ":"
    StrCpy $R5 "bad"
  ${ElseIf} $R1 ${Contains} "*"
    StrCpy $R5 "bad"
  ${ElseIf} $R1 ${Contains} "?"
    StrCpy $R5 "bad"
  ${ElseIf} $R1 ${Contains} "/"
    StrCpy $R5 "bad"
  ${Else}
    StrCpy $R2 $R1 1
    ${If} $R2 S== "\"
      StrCpy $R5 "bad"
    ${EndIf}
  ${EndIf}
!macroend

; ---------------------------------------------------------------------------
; 共享宏：从句柄参数读一行到 $R9 并去掉行尾 CRLF；读完后 $R9 为空串且 Errors 置位。
; 破坏 $R2。调用方须保证句柄有效。
; ---------------------------------------------------------------------------
!macro ReadManifestLine _H
  StrCpy $R9 ""
  ClearErrors
  FileRead ${_H} $R9
  ${IfNot} ${Errors}
    ; 去掉行尾 LF，再去掉可能的 CR
    StrCpy $R2 $R9 1 -1
    ${If} $R2 == "$\n"
      StrCpy $R9 $R9 -1
    ${EndIf}
    StrCpy $R2 $R9 1 -1
    ${If} $R2 == "$\r"
      StrCpy $R9 $R9 -1
    ${EndIf}
  ${EndIf}
!macroend

!define MUI_ABORTWARNING
!ifndef GyanisScribeIco
  ; 安装包图标需要 .ico 源文件，由 -DGyanisScribeIco 经 scripts/WindowsPackage.ps1 传入。
!else
  !define MUI_ICON "${GyanisScribeIco}"
  !define MUI_UNICON "${GyanisScribeIco}"
!endif

!insertmacro MUI_PAGE_WELCOME
; 许可页要用户先看到本软件自己的许可协议（仓库根 LICENSE.txt，不是第三方清单汇总）。
; 清单位于 licenses/ 与 docs/ThirdPartyLicenses.md，第三方声明不与这个许可页混淆。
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

  ; 目标目录守卫：先校验 $INSTDIR 再写/删任何文件。
  !insertmacro ValidateInstallDir
  ${If} $R9 != ""
    MessageBox MB_OK|MB_ICONSTOP "无法安装智录：$R9。$\r$\n请改用专用安装目录（例如 C:\Program Files\GyanisScribe）。"
    Abort
  ${EndIf}

  ; 运行中的程序会锁文件，也让装/卸结果不可预期：一律中止并要求先退出。
  !insertmacro EnsureProcessesStopped
  ${If} $R9 != ""
    MessageBox MB_OK|MB_ICONSTOP "无法安装智录：$R9。$\r$\n请先退出智录并等待录制/转码结束后重试。"
    Abort
  ${EndIf}

  ; 升级：覆盖前把旧版本安装清单另存到 $PLUGINSDIR，覆盖完成后据此清理已废弃文件。
  StrCpy $R0 "0"
  InitPluginsDir
  ${If} ${FileExists} "$INSTDIR\install-manifest.txt"
    ClearErrors
    FileOpen $R1 "$INSTDIR\install-manifest.txt" r
    ${IfNot} ${Errors}
      ClearErrors
      FileOpen $R6 "$PLUGINSDIR\old-manifest.txt" w
      ${IfNot} ${Errors}
        ${Do}
          !insertmacro ReadManifestLine $R1
          ${If} ${Errors}
            ${Break}
          ${EndIf}
          FileWrite $R6 "$R9$\r$\n"
        ${Loop}
        FileClose $R6
        StrCpy $R0 "1"
      ${EndIf}
      FileClose $R1
    ${EndIf}
  ${EndIf}

  SetOutPath "$INSTDIR"
  File /r "${GyanisScribeStage}\*.*"

  ; 安装包必须带清单，否则卸载/升级无法安全界定文件范围：直接中止。
  ${IfNot} ${FileExists} "$INSTDIR\install-manifest.txt"
    MessageBox MB_OK|MB_ICONSTOP "安装包缺少 install-manifest.txt，无法继续安装。请改用完整安装包。"
    Abort
  ${EndIf}

  ; 升级清理：旧清单里有、新清单里没有的文件属于废弃文件（旧版 DLL/插件等），删除；
  ; 新旧清单都有的文件保持新版不动；旧清单之外的未知文件不碰。
  ${If} $R0 == "1"
    ClearErrors
    FileOpen $R0 "$PLUGINSDIR\old-manifest.txt" r
    ${IfNot} ${Errors}
      ${Do}
        !insertmacro ReadManifestLine $R0
        ${If} ${Errors}
          ${Break}
        ${EndIf}
        ${If} $R9 == ""
          ${Continue}
        ${EndIf}
        StrCpy $R1 $R9
        !insertmacro IsSafeManifestEntry
        ${If} $R5 == "ok"
          StrCpy $R4 "1"
          ClearErrors
          FileOpen $R6 "$INSTDIR\install-manifest.txt" r
          ${IfNot} ${Errors}
            StrCpy $R4 "0"
            ${Do}
              !insertmacro ReadManifestLine $R6
              ${If} ${Errors}
                ${Break}
              ${EndIf}
              ${If} $R9 S== $R1
                StrCpy $R4 "1"
                ${Break}
              ${EndIf}
            ${Loop}
            FileClose $R6
          ${EndIf}
          ${If} $R4 == "0"
            ${If} ${FileExists} "$INSTDIR\$R1"
              Delete "$INSTDIR\$R1"
            ${EndIf}
          ${EndIf}
        ${EndIf}
      ${Loop}
      FileClose $R0
    ${EndIf}
    ; 第二遍：废弃文件删完后，只移除变空的目录（RMDir 不带 /r，非空目录不会被删）。
    ClearErrors
    FileOpen $R0 "$PLUGINSDIR\old-manifest.txt" r
    ${IfNot} ${Errors}
      ${Do}
        !insertmacro ReadManifestLine $R0
        ${If} ${Errors}
          ${Break}
        ${EndIf}
        ${If} $R9 == ""
          ${Continue}
        ${EndIf}
        StrCpy $R1 $R9
        !insertmacro IsSafeManifestEntry
        ${If} $R5 == "ok"
          ${If} $R1 ${Contains} "\"
            ${GetParent} "$R1" $R4
            ${If} $R4 != ""
            ${AndIf} $R4 S!= $R1
              RMDir "$INSTDIR\$R4"
            ${EndIf}
          ${EndIf}
        ${EndIf}
      ${Loop}
      FileClose $R0
    ${EndIf}
    Delete "$PLUGINSDIR\old-manifest.txt"
  ${EndIf}

  WriteRegStr HKLM "Software\Gyanis\GyanisScribe" "InstallDir" "$INSTDIR"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "DisplayName" "智录 GyanisScribe"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "DisplayVersion" "${GyanisScribeVersion}"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "Publisher" "Gyanis"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "UninstallString" "$INSTDIR\Uninstaller.exe"
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "NoModify" 1
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "NoRepair" 1

  ; 应用内「应用」页这一行缺图标、占用、和主页链接：没有图标，
  ; 缺写 EstimatedSize 就不显示占用，缺写 URLInfoAbout 点不出产品主页；这里都补齐。
  ; 占用量由 ${GetSize} 在安装时按实际文件计算（/S=0K 返回单位为 KB 的低 32 位）。
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "DisplayIcon" "$INSTDIR\GyanisScribe.exe"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "URLInfoAbout" "https://github.com/Gyanis9/GyanisScribe"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "InstallLocation" "$INSTDIR"
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  WriteRegDWORD HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "EstimatedSize" $0

  ; 0.1.0 的快捷方式建在当前用户目录里；先清掉当前用户侧旧的一份再建全用户快捷方式。
  SetShellVarContext current
  Delete "$SMPROGRAMS\智录\智录.lnk"
  Delete "$SMPROGRAMS\智录\卸载智录.lnk"
  RMDir "$SMPROGRAMS\智录"
  Delete "$DESKTOP\智录.lnk"

  ; 装在 Program Files 是全机的，快捷方式也放全机；SetShellVarContext 默认是 current，只有执行安装器时没有区别。
  ; 同一台机器上别的用户看不到当前用户那份，卸载也清不到，所以统一建全机并清掉旧的一份。
  SetShellVarContext all
  CreateDirectory "$SMPROGRAMS\智录"
  CreateShortCut "$SMPROGRAMS\智录\智录.lnk" "$INSTDIR\GyanisScribe.exe"
  CreateShortCut "$SMPROGRAMS\智录\卸载智录.lnk" "$INSTDIR\Uninstaller.exe"
  CreateShortCut "$DESKTOP\智录.lnk" "$INSTDIR\GyanisScribe.exe"

  ; WriteUninstaller 只能写在安装段（写在卸载段会被 makensis 直接拒绝：
  ; "WriteUninstaller only valid from install"），生成的文件要用注册表的 UninstallString 指向一致。
  WriteUninstaller "$INSTDIR\Uninstaller.exe"
SectionEnd

Section "Uninstall"
  ; 卸载同样先过目录守卫和进程检查：绝不执行 RMDir /r "$INSTDIR"。
  !insertmacro ValidateInstallDir
  ${If} $R9 != ""
    MessageBox MB_OK|MB_ICONSTOP "无法卸载智录：$R9。$\r$\n安装目录校验失败，未删除任何文件。"
    Abort
  ${EndIf}

  !insertmacro EnsureProcessesStopped
  ${If} $R9 != ""
    MessageBox MB_OK|MB_ICONSTOP "无法卸载智录：$R9。$\r$\n请先退出智录并等待录制/转码结束后重试。"
    Abort
  ${EndIf}

  ; 没有安装清单就不删任何文件（旧版没有清单，无法安全界定范围）：保留注册表项以便重试。
  ${IfNot} ${FileExists} "$INSTDIR\install-manifest.txt"
    MessageBox MB_OK|MB_ICONSTOP "找不到安装清单 $INSTDIR\install-manifest.txt，无法确定安装文件范围，已取消卸载。$\r$\n$INSTDIR 中的文件未删除；请安装新版后再卸载，或手动清理该目录。"
    Abort
  ${EndIf}
  ; 旧版安装没有清单，但新版安装器覆盖后会生成清单；因此旧版用户先安装新版再卸载即可。

  ; 第一遍：只按清单逐行删除文件；校验不通过的清单行直接跳过。
  ClearErrors
  FileOpen $R0 "$INSTDIR\install-manifest.txt" r
  ${IfNot} ${Errors}
    ${Do}
      !insertmacro ReadManifestLine $R0
      ${If} ${Errors}
        ${Break}
      ${EndIf}
      ${If} $R9 == ""
        ${Continue}
      ${EndIf}
      StrCpy $R1 $R9
      !insertmacro IsSafeManifestEntry
      ${If} $R5 == "ok"
        ${If} ${FileExists} "$INSTDIR\$R1"
          Delete "$INSTDIR\$R1"
        ${EndIf}
      ${EndIf}
    ${Loop}
    FileClose $R0
  ${Else}
    MessageBox MB_OK|MB_ICONSTOP "无法读取安装清单 $INSTDIR\install-manifest.txt，已取消卸载，未删除任何文件。"
    Abort
  ${EndIf}

  ; 第二遍：文件删完后逐行移除变空的父目录（RMDir 不带 /r：有内容就失败，不会误删）。
  ClearErrors
  FileOpen $R0 "$INSTDIR\install-manifest.txt" r
  ${IfNot} ${Errors}
    ${Do}
      !insertmacro ReadManifestLine $R0
      ${If} ${Errors}
        ${Break}
      ${EndIf}
      ${If} $R9 == ""
        ${Continue}
      ${EndIf}
      StrCpy $R1 $R9
      !insertmacro IsSafeManifestEntry
      ${If} $R5 == "ok"
        ${If} $R1 ${Contains} "\"
          ${GetParent} "$R1" $R4
          ${If} $R4 != ""
          ${AndIf} $R4 S!= $R1
            RMDir "$INSTDIR\$R4"
          ${EndIf}
        ${EndIf}
      ${EndIf}
    ${Loop}
    FileClose $R0
  ${EndIf}

  ; 清单文件与卸载器自身不在清单里；卸载器由 NSIS 从临时副本运行，这里删除安装目录中的副本。
  Delete "$INSTDIR\install-manifest.txt"
  Delete "$INSTDIR\Uninstaller.exe"
  ; 只移除空目录；清单之外的未知文件保留，$INSTDIR 非空时这次 RMDir 自然失败。
  RMDir "$INSTDIR"

  ; 与安装段对称：全机快捷方式先清。
  SetShellVarContext all
  Delete "$SMPROGRAMS\智录\智录.lnk"
  Delete "$SMPROGRAMS\智录\卸载智录.lnk"
  RMDir "$SMPROGRAMS\智录"
  Delete "$DESKTOP\智录.lnk"

  ; 0.1.0 曾把快捷方式建在当前用户里，卸载时连带清理当前用户残留。
  SetShellVarContext current
  Delete "$SMPROGRAMS\智录\智录.lnk"
  Delete "$SMPROGRAMS\智录\卸载智录.lnk"
  RMDir "$SMPROGRAMS\智录"
  Delete "$DESKTOP\智录.lnk"
  ; 自启项写在当前用户的 Run 里，卸载时一并摘掉，避免残留指向已删目录的项目。
  DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "GyanisScribe"
  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe"
  DeleteRegKey HKLM "Software\Gyanis\GyanisScribe"
SectionEnd