; 智录 GyanisScribe Windows 安装脚本（NSIS 3）
;
; 由 scripts/WindowsPackage.ps1 调用：staging 已放好 Qt 运行时、插件与 ffmpeg。
; 版本由 project(... VERSION) 经 -DGyanisScribeVersion 传入，stage 由 -DGyanisScribeStage 传入。
; stage 目录必须带 install-manifest.txt（打包脚本生成，逐行列出安装文件）。
;
; 安全边界（R5）：
;   - 安装和卸载都先校验 $INSTDIR：非空、X:\ 绝对路径、以 \GyanisScribe 结尾、
;     不含 .. / 通配符 / 多余冒号，且不落在 Windows / System32 / SysWOW64 / TEMP 内。
;     不使用 InstallDirRegKey：安装目录不从注册表隐式继承；.onInit 显式检测上次安装目录，
;     每个候选都经 ValidateInstallDir 校验，命令行 /D= 显式指定的目录优先。
;   - 安装和卸载前都检查 GyanisScribe.exe 与 ffmpeg.exe 进程：交互模式先提示（含未保存数据
;     警告），再请求智录优雅退出（--quit-for-update）并轮询等待，仍未退出时再次确认后强制
;     结束；静默（/S 或 /UPDATE）直接继续。无法确认进程状态或结束失败则中止。
;   - 卸载只按安装清单删除文件，然后只删除变空的目录；清单之外的未知文件保留。
;   - 升级时先保存旧清单，覆盖完成后删除旧清单里有、新清单里没有的文件（清理废弃 DLL）。
;
Unicode true
!include "MUI2.nsh"
!include "LogicLib.nsh"
; FileFunc.nsh 提供 ${GetSize}（卸载页登记占用空间）、${GetParent}（清理空目录）与 ${GetParameters}/${GetOptions}（识别 /UPDATE）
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

; /UPDATE：由应用内更新以静默方式启动的升级，不弹确认框，安装成功后自动重启智录。
Var GyanisUpdateFlag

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
; 共享校验宏：检查 <进程>.exe 是否在运行。输出变量 = "1" 运行中 / "0" 未运行；
; tasklist 返回非 0 时置 $R9 为中文原因。破坏 $R1、$R2。
; ---------------------------------------------------------------------------
!macro IsProcessRunning procName outVar
  StrCpy ${outVar} "0"
  ClearErrors
  nsExec::ExecToStack '"$SYSDIR\tasklist.exe" /FI "IMAGENAME eq ${procName}.exe" /NH /FO CSV'
  Pop $R1
  Pop $R2
  ${If} $R1 != "0"
    StrCpy $R9 "无法确认 ${procName}.exe 是否在运行（tasklist 返回 $R1）"
  ${ElseIf} $R2 ${Contains} '"${procName}.exe"'
    StrCpy ${outVar} "1"
  ${EndIf}
!macroend

; ---------------------------------------------------------------------------
; 共享校验宏：检查并结束运行中的 GyanisScribe.exe 与 ffmpeg.exe。
; 输出 $R9（空串=可继续，否则为中文原因，由调用方报错并 Abort）。tasklist 查不到时报错
; 而不是放行。交互模式先提示，再请求智录保存并优雅退出；约 8 秒内仍未退出则再次确认后
; 强制结束。静默（/S 或 /UPDATE）不弹确认框，直接走强制结束。用户取消时在宏内 Abort，
; 此时尚未改动任何安装文件。破坏 $R1..$R5、$R9。
; ---------------------------------------------------------------------------
!macro EnsureProcessesStopped
  StrCpy $R9 ""
  StrCpy $R3 "0"
  StrCpy $R4 "0"
  !insertmacro IsProcessRunning GyanisScribe $R3
  ${If} $R9 == ""
    !insertmacro IsProcessRunning ffmpeg $R4
  ${EndIf}
  ${If} $R9 == ""
  ${AndIf} $R3 == "1"
  ${OrIf} $R4 == "1"
    ; 交互模式先确认一次（涵盖智录与 ffmpeg，含其他程序正在使用的 ffmpeg）；
    ; 静默 /S 或 /UPDATE 不弹提示，直接继续。
    ${IfNot} ${Silent}
    ${AndIf} $GyanisUpdateFlag != "1"
      ${If} ${Cmd} `MessageBox MB_OKCANCEL|MB_ICONEXCLAMATION|MB_DEFBUTTON2 "智录或 ffmpeg 正在运行。$\r$\n$\r$\n继续前会先请求智录保存并退出；若它仍未退出，将强制结束旧进程。仍在运行的 ffmpeg 进程也会被强制结束，其中可能包括其他程序正在使用的 ffmpeg。$\r$\n$\r$\n正在录制、记录步骤或标注而尚未保存的内容可能丢失，请先保存并取消后再继续。$\r$\n$\r$\n确定要继续吗？" IDCANCEL`
        Abort
      ${EndIf}
    ${EndIf}
    ; 智录在运行：先请求旧实例保存并优雅退出，轮询等待至多约 8 秒。
    ${If} $R3 == "1"
      ${If} ${FileExists} "$INSTDIR\GyanisScribe.exe"
        ClearErrors
        nsExec::ExecToStack '"$INSTDIR\GyanisScribe.exe" --quit-for-update'
        Pop $R1
        Pop $R2
        StrCpy $R5 "0"
        ${Do}
          Sleep 500
          IntOp $R5 $R5 + 1
          !insertmacro IsProcessRunning GyanisScribe $R3
          ${If} $R9 != ""
            ${Break}
          ${EndIf}
          ${If} $R3 == "0"
            ${Break}
          ${EndIf}
          ${If} $R5 >= 16
            ${Break}
          ${EndIf}
        ${Loop}
      ${EndIf}
      ${If} $R9 == ""
      ${AndIf} $R3 == "1"
        ; 仍未退出：静默/UPDATE 直接强制结束；交互模式再问一次，默认「否」。
        StrCpy $R5 "0"
        ${If} ${Silent}
          StrCpy $R5 "1"
        ${ElseIf} $GyanisUpdateFlag == "1"
          StrCpy $R5 "1"
        ${Else}
          ${If} ${Cmd} `MessageBox MB_YESNO|MB_ICONEXCLAMATION|MB_DEFBUTTON2 "智录还没有退出（可能正在等待你处理未保存的工作）。要强制结束并继续吗？强制结束会丢失未保存的录制/步骤/标注。" IDYES`
            StrCpy $R5 "1"
          ${EndIf}
        ${EndIf}
        ${If} $R5 != "1"
          Abort
        ${EndIf}
        ClearErrors
        nsExec::ExecToStack '"$SYSDIR\taskkill.exe" /F /IM GyanisScribe.exe'
        Pop $R1
        Pop $R2
        !insertmacro IsProcessRunning GyanisScribe $R3
        ${If} $R9 == ""
        ${AndIf} $R3 == "1"
          StrCpy $R9 "强制结束 GyanisScribe.exe 后它仍在运行"
        ${EndIf}
      ${EndIf}
    ${EndIf}
    ; ffmpeg 在运行：上面的首次确认已说明会结束其他程序的 ffmpeg 进程，直接强制结束并复核。
    ${If} $R9 == ""
    ${AndIf} $R4 == "1"
      ClearErrors
      nsExec::ExecToStack '"$SYSDIR\taskkill.exe" /F /IM ffmpeg.exe'
      Pop $R1
      Pop $R2
      !insertmacro IsProcessRunning ffmpeg $R4
      ${If} $R9 == ""
      ${AndIf} $R4 == "1"
        StrCpy $R9 "强制结束 ffmpeg.exe 后它仍在运行"
      ${EndIf}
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

; ---------------------------------------------------------------------------
; 安装初始化（交互与静默都执行）：
;   - 识别 /UPDATE（可出现在参数串任意位置）：静默升级，不弹确认框，成功后自动重启。
;   - 自动填入上次安装目录：命令行 /D= 显式给出且不同于默认目录时优先保留（由安装段
;     的 ValidateInstallDir 校验，非法则报错，不会被静默替换）；否则依次尝试注册表里
;     记录的上次安装目录，候选逐个经 ValidateInstallDir 校验（会规范化并回写），通过的
;     第一个生效；都不可用时默认目录已有主程序就沿用，否则保持默认目录（全新安装）。
;     不使用 InstallDirRegKey：检测是显式的，每个候选都过同一套目录守卫。
; ---------------------------------------------------------------------------
Function .onInit
  StrCpy $GyanisUpdateFlag "0"
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/UPDATE" $R1
  ${IfNot} ${Errors}
    StrCpy $GyanisUpdateFlag "1"
  ${EndIf}

  ${If} $INSTDIR == "$PROGRAMFILES64\GyanisScribe"
    ; $R0 标记是否已有注册表候选通过校验（ValidateInstallDir 不碰 $R0）。
    StrCpy $R0 "0"
    ReadRegStr $R1 HKLM "Software\Gyanis\GyanisScribe" "InstallDir"
    ${If} $R1 != ""
      StrCpy $INSTDIR $R1
      !insertmacro ValidateInstallDir
      ${If} $R9 == ""
        StrCpy $R0 "1"
      ${Else}
        ; 候选非法：回退默认目录，继续试下一个来源。
        StrCpy $INSTDIR "$PROGRAMFILES64\GyanisScribe"
      ${EndIf}
    ${EndIf}
    ${If} $R0 != "1"
      ReadRegStr $R1 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\GyanisScribe" "InstallLocation"
      ${If} $R1 != ""
        StrCpy $INSTDIR $R1
        !insertmacro ValidateInstallDir
        ${If} $R9 == ""
          StrCpy $R0 "1"
        ${Else}
          StrCpy $INSTDIR "$PROGRAMFILES64\GyanisScribe"
        ${EndIf}
      ${EndIf}
    ${EndIf}
    ; 兜底：两个注册表候选都没有可用值时，保持默认目录（默认目录里已有智录主程序就沿用，
    ; 否则全新安装到默认目录）。检测到的注册表目录已通过校验时不会被这里覆盖。
    ${If} $R0 != "1"
    ${AndIf} ${FileExists} "$PROGRAMFILES64\GyanisScribe\GyanisScribe.exe"
      StrCpy $INSTDIR "$PROGRAMFILES64\GyanisScribe"
    ${EndIf}
  ${EndIf}
FunctionEnd

; 完成页「立即启动智录」勾选后的动作：静默安装不会走到完成页；交互安装且带 /UPDATE
; 时安装段末尾已经自动重启过，这里不再重复启动。
Function LaunchAfterInstall
  ${If} $GyanisUpdateFlag != "1"
    Exec '"$INSTDIR\GyanisScribe.exe"'
  ${EndIf}
FunctionEnd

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
!define MUI_FINISHPAGE_RUN_FUNCTION LaunchAfterInstall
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

  ; 运行中的程序会锁文件，也让装/卸结果不可预期：交互模式先提示，确认后请求智录优雅
  ; 退出并轮询等待，仍未退出再确认后强制结束；静默（/S、/UPDATE）直接结束旧进程。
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

  ; 应用内更新（/UPDATE）：安装成功后自动重启智录。静默安装没有完成页；交互安装的完成页
  ; 启动动作由 LaunchAfterInstall 负责且不会在更新模式下重复启动。
  ${If} $GyanisUpdateFlag == "1"
    Exec '"$INSTDIR\GyanisScribe.exe"'
  ${EndIf}
SectionEnd

Section "Uninstall"
  ; 卸载同样先过目录守卫和进程检查（交互先提示，静默直接结束旧进程）：绝不执行 RMDir /r "$INSTDIR"。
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
