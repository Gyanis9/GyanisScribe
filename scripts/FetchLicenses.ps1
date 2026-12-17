# Fetches the third-party license texts that must travel inside the Windows package.
# Keep this file ASCII-only: Windows PowerShell 5.1 reads .ps1 as the ANSI codepage unless a BOM is
# present, so non-ASCII comments here would garble the script body.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\FetchLicenses.ps1
#
# Every URL is pinned to a released version so a package cannot quietly pick up a different text,
# each file is checked for a marker line taken from that license, and every existing or fetched
# file is checked against a pinned SHA-256. The marker alone is not enough: a stub or a locally
# edited license containing the same header would otherwise be accepted as-is, and one fetch once
# returned a 14-byte "404: Not Found" page that still looked like a file in the folder listing.

$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $PSScriptRoot)

$licenses = @(
    [pscustomobject]@{ File = 'Qt-LGPL-3.0.txt';        Url = 'https://www.gnu.org/licenses/lgpl-3.0.txt'; Marker = 'GNU LESSER GENERAL PUBLIC LICENSE'; Sha256 = 'E3A994D82E644B03A792A930F574002658412F62407F5FEE083F2555C5F23118' }
    [pscustomobject]@{ File = 'FFmpeg-GPL-3.0.txt';     Url = 'https://www.gnu.org/licenses/gpl-3.0.txt';  Marker = 'GNU GENERAL PUBLIC LICENSE'; Sha256 = '3972DC9744F6499F0F9B2DBF76696F2AE7AD8AF9B23DDE66D6AF86C9DFB36986' }
    [pscustomobject]@{ File = 'OnnxRuntime-MIT.txt';    Url = 'https://raw.githubusercontent.com/microsoft/onnxruntime/v1.32.0/LICENSE'; Marker = 'MIT License'; Sha256 = '2F07C72751AED99790B8A4869CF2311DF85A860B22DED05FA22803587A48922C' }
    [pscustomobject]@{ File = 'PaddleOCR-Apache-2.0.txt'; Url = 'https://www.apache.org/licenses/LICENSE-2.0.txt'; Marker = 'Apache License'; Sha256 = 'CFC7749B96F63BD31C3C42B5C471BF756814053E847C10F3EB003417BC523D30' }
    [pscustomobject]@{ File = 'RapidOCR-Apache-2.0.txt';  Url = 'https://www.apache.org/licenses/LICENSE-2.0.txt'; Marker = 'Apache License'; Sha256 = 'CFC7749B96F63BD31C3C42B5C471BF756814053E847C10F3EB003417BC523D30' }
    [pscustomobject]@{ File = 'Spdlog-MIT.txt';         Url = 'https://raw.githubusercontent.com/gabime/spdlog/v1.17.0/LICENSE'; Marker = 'MIT License'; Sha256 = 'D8CFAAE20761042AC00DFF862A1A9F31A437CBE337EA9AA8C13285222B7086C5' }
    [pscustomobject]@{ File = 'Zxing-Apache-2.0.txt';   Url = 'https://raw.githubusercontent.com/zxing-cpp/zxing-cpp/v3.1.1/LICENSE'; Marker = 'Apache License'; Sha256 = '2E54CD84A645BEA25943C75DD8AE67CB291E66A47A11578333C9B4B3B6B86C85' }
    [pscustomobject]@{ File = 'GoogleTest-BSD-3-Clause.txt'; Url = 'https://raw.githubusercontent.com/google/googletest/v1.17.0/LICENSE'; Marker = 'Redistribution and use in source and binary forms'; Sha256 = '9702DE7E4117A8E2B20DAFAB11FFDA58C198AEDE066406496BEF670D40A22138' }
    # The vendored projection reports CPPWINRT_VERSION "2.0.250303.5" (see vendor/WinRt/winrt/base.h),
    # but that build is only published as a NuGet package -- no git tag. 2.0.250303.1 is the nearest
    # tagged ref and its LICENSE is byte-identical to the one shipped with our generated headers.
    [pscustomobject]@{ File = 'WinRtProjection-MIT.txt'; Url = 'https://raw.githubusercontent.com/microsoft/cppwinrt/2.0.250303.1/LICENSE'; Marker = 'MIT License'; Sha256 = 'C2CFCCB812FE482101A8F04597DFC5A9991A6B2748266C47AC91B6A5AAE15383' }
)

New-Item -ItemType Directory -Force -Path 'licenses' | Out-Null

foreach ($license in $licenses) {
    if ($license.Sha256 -notmatch '^[0-9A-Fa-f]{64}$') { throw "$($license.File): Sha256 is not pinned (64 hex digits required)" }
    $target = Join-Path 'licenses' $license.File
    # Re-downloading a file that already passes both checks would make every packaging run
    # depend on the network; the pinned URL only matters when the text is missing or wrong.
    if (Test-Path -LiteralPath $target) {
        $existingHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $target).Hash
        $existingText = Get-Content -Raw -LiteralPath $target
        if (($existingHash -eq $license.Sha256) -and $existingText -and ($existingText -match [regex]::Escape($license.Marker))) {
            Write-Output "[ok] $($license.File) already in place (hash verified)"
            continue
        }
        Write-Output "[refetch] $($license.File) on disk does not match the pinned license ($existingHash)"
        Remove-Item -Force -LiteralPath $target
    }
    & curl.exe --fail --silent --show-error --location --retry 5 --retry-all-errors --max-time 180 $license.Url --output $target
    if ($LASTEXITCODE -ne 0) {
        if (Test-Path -LiteralPath $target) { Remove-Item -Force -LiteralPath $target }
        throw "$($license.File): download failed from $($license.Url) (exit $LASTEXITCODE)"
    }
    $fetchedHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $target).Hash
    $text = Get-Content -Raw -LiteralPath $target
    if (($fetchedHash -ne $license.Sha256) -or -not $text -or ($text -notmatch [regex]::Escape($license.Marker))) {
        Remove-Item -Force -LiteralPath $target
        throw "$($license.File): fetched from $($license.Url) but it is not the pinned license (sha256 $fetchedHash, expected $($license.Sha256), marker checked)"
    }
    Write-Output "[ok] $($license.File) fetched and hash verified ($($fetchedHash))"
}
