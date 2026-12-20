; Manifest reader for install-manifest.txt: explicit EOF flag, never rely on the NSIS error flag after a macro.
; NSIS IfErrors checks and clears the error flag; LogicLib ${Errors} / ${IfNot} ${Errors} both expand to it.
; The 0.1.4 reader used ${IfNot} ${Errors} inside the macro, so callers testing ${If} ${Errors} never saw EOF.
; Now FileRead's error is captured immediately into $GyanisManifestEof: 1 = end of file, 0 = line read.
; Output $R9 (trailing LF and optional CR stripped); clobbers $R2 and $GyanisManifestEof. Caller must pass a valid handle.
Var GyanisManifestEof

!macro ReadManifestLine _H
  StrCpy $R9 ""
  StrCpy $GyanisManifestEof "0"
  ClearErrors
  FileRead ${_H} $R9
  ${If} ${Errors}
    StrCpy $GyanisManifestEof "1"
  ${EndIf}
  ${If} $GyanisManifestEof == "0"
    ; Strip trailing LF, then a possible CR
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
