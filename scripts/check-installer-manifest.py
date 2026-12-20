"""NSIS 安装清单读取门禁：ReadManifestLine 必须把 EOF 收进显式标志，调用方据此退出循环。

0.1.4 的安装器把 EOF 留在 NSIS 错误标志里，宏内的 ${IfNot} ${Errors} 会清掉它，
调用方 ${If} ${Errors} 恒为假，读到文件尾后死循环。这里静态钉住新契约。
用法: python scripts/check-installer-manifest.py --packaging packaging
"""

import argparse
import re
import sys
from pathlib import Path


def strip_comment(line):
    """去掉 NSIS 行注释（$ 转义不处理，注释不会以转义分号开头）。"""
    return line.split(';', 1)[0].strip()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--packaging', required=True)
    args = parser.parse_args()
    root = Path(args.packaging)
    include = root / 'ManifestFile.nsh'
    script = root / 'GyanisScribe.nsi'
    errors = []
    if not include.is_file() or not script.is_file():
        print('[失败] 找不到 packaging/ManifestFile.nsh 或 packaging/GyanisScribe.nsi')
        return 1
    inc_lines = [strip_comment(x) for x in include.read_text(encoding='utf-8-sig').splitlines()]
    try:
        start = inc_lines.index(next(x for x in inc_lines if x.startswith('!macro ReadManifestLine')))
        end = inc_lines.index('!macroend', start)
    except (StopIteration, ValueError):
        print('[失败] ManifestFile.nsh 里没有完整的 !macro ReadManifestLine ... !macroend')
        return 1
    body = inc_lines[start + 1:end]
    try:
        read_at = next(i for i, x in enumerate(body) if x.startswith('FileRead ${_H} $R9'))
    except StopIteration:
        print('[失败] ReadManifestLine 没有读 $R9 的 FileRead ${_H} $R9')
        return 1
    tail = [x for x in body[read_at + 1:] if x]
    flag = None
    if len(tail) >= 3 and tail[0] == '${If} ${Errors}':
        m = re.match(r'^StrCpy\s+(\$\w+)\s+"?1"?$', tail[1])
        if m:
            flag = m.group(1)
    if flag is None:
        errors.append('ReadManifestLine 在 FileRead 后没有紧跟 ${If} ${Errors} -> StrCpy <EOF标志> 1')
    charset = [x for x in body if '${Errors}' in x or re.search(r'\bIfErrors\b', x) or '${IfNot}' in x and 'Errors' in x]
    if flag is not None and len(charset) != 1:
        errors.append('ReadManifestLine 在捕获 EOF 之外还检查了 ${Errors}（IfErrors 会清错误标志）：' + str(charset))
    declared = any(re.match(r'^Var\s+' + re.escape(flag.lstrip('$')) + r'$', x) for x in inc_lines[:start]) if flag else False
    if flag is not None and not declared:
        errors.append('EOF 标志 ' + flag + ' 没有在宏外用 Var 声明')
    nsi_lines = [strip_comment(x) for x in script.read_text(encoding='utf-8-sig').splitlines()]
    call_sites = 0
    for i, line in enumerate(nsi_lines):
        m = re.match(r'^!insertmacro\s+ReadManifestLine\s+(\$\w+)\s*$', line)
        if not m:
            continue
        call_sites += 1
        after = [x for x in nsi_lines[i + 1:i + 6] if x]
        if flag is None or len(after) < 2 or after[0] != '${If} ' + flag + ' == 1' or after[1] != '${Break}':
            errors.append(script.name + ':' + str(i + 1) + ' 的 ReadManifestLine 调用后没有紧跟 ${If} ' + str(flag) + ' == 1 然后 ${Break}：' + repr(after[:2]))
    if call_sites == 0:
        errors.append('GyanisScribe.nsi 里没有 ReadManifestLine 调用点')
    if errors:
        for e in errors:
            print('[失败] ' + e)
        return 1
    print('[通过] ReadManifestLine 收显式 EOF 标志（%s），%d 处调用点都据此退出循环' % (flag, call_sites))
    return 0


if __name__ == '__main__':
    sys.exit(main())
