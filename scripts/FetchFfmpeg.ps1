# Fetches the pinned ffmpeg build that ships inside the installer.
# Keep this file ASCII-only: Windows PowerShell 5.1 reads .ps1 as the ANSI codepage.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts/FetchFfmpeg.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts/FetchFfmpeg.ps1 -ShowChecksum
#
# Why a fetch step instead of committing the binary: a 100 MB exe in git history is paid for by
# every clone forever, while the *installer* is the artifact that has to be self-contained.
#
# The SHA-256 of the zip, the SHA-256 and byte length of the ffmpeg.exe member inside it are all
# pinned in this file, and a verified extraction leaves a stamp next to the executable. The fast
# path re-hashes the installed executable every time, so reusing a vendor/Ffmpeg/ffmpeg.exe that
# somebody dropped in (or a tampered one) is refused instead of trusted because a stamp exists.
#
# Offline fallback: put the zip at vendor/Ffmpeg/<pinned file name> by hand; the checksum still
# has to match before anything is extracted.

param(
    # Prints the hash of the zip that is already on disk and stops. Used once, to fill in
    # $expectedSha256 for a new pinned version -- an empty value below is an error, never a skip.
    [switch]$ShowChecksum
)

$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $PSScriptRoot)

$version = '9.0.2'
$zipName = "ffmpeg-$version-essentials_build.zip"
$url     = "https://www.gyan.dev/ffmpeg/builds/packages/$zipName"
# Pinned from the upstream sidecar ($url.sha256) and re-checked against the bytes actually
# downloaded here -- the two agreed, so this is the release the packager was tested with.
$expectedSha256 = '60F467265B1E312373DBCD92200C2618A74850F98D3D078E94296BB3FA2047BA'
# Pinned from the vendored ffmpeg.exe that was extracted from the zip above and used for release
# validation. Size is checked alongside the hash so a truncated member never reaches the vendor dir.
$expectedExeSha256 = '3256173F3F8BFFD7DF12227C68ADF68025EDB1832273A9530688A7BB1ED8EDEC'
$expectedExeLength = 105423872

$vendor = Join-Path 'vendor' 'Ffmpeg'
$zip    = Join-Path $vendor $zipName
$exe    = Join-Path $vendor 'ffmpeg.exe'
$stamp  = Join-Path $vendor 'verified-sha256.txt'

if ($ShowChecksum) {
    if (-not (Test-Path $zip)) { throw "no zip at $zip to hash; let the script fetch it first" }
    Write-Output "[hash] $((Get-FileHash -Algorithm SHA256 $zip).Hash)"
    exit 0
}

if ([string]::IsNullOrWhiteSpace($expectedSha256)) {
    throw '$expectedSha256 is not pinned. Run this script with -ShowChecksum once the zip is on disk, put the printed hash into the script, then re-run -- packaging without a pinned hash is refused.'
}

if ([string]::IsNullOrWhiteSpace($expectedExeSha256)) {
    throw '$expectedExeSha256 is not pinned; refusing to trust any ffmpeg.exe without its own hash.'
}

if ((Test-Path $exe) -and (Test-Path $stamp) -and ((Get-Content -Raw -LiteralPath $stamp).Trim() -eq $expectedSha256)) {
    # Recompute, never trust the stamp alone: the stamp only says which zip was once extracted.
    $installedLength = (Get-Item -LiteralPath $exe).Length
    $installedHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $exe).Hash
    if (($installedHash -ne $expectedExeSha256) -or ($installedLength -ne $expectedExeLength)) {
        throw "vendored $exe does not match the pinned ffmpeg.exe (expected $expectedExeSha256 / $expectedExeLength bytes, got $installedHash / $installedLength bytes); delete it and re-run to restore the verified binary"
    }
    Write-Output "[ok] ffmpeg already vendored and verified (re-hashed): $exe"
    exit 0
}

New-Item -ItemType Directory -Force -Path $vendor | Out-Null

if (-not (Test-Path $zip)) {
    Write-Output "[fetch] $url"
    # -C - resumes, --retry keeps a slow link from aborting the whole package build
    & curl.exe --fail --location --retry 30 --retry-delay 5 -C - --output $zip $url
    if ($LASTEXITCODE -ne 0) {
        throw "cannot fetch ffmpeg. Put the zip at $zip manually (source: $url), then re-run."
    }
}

$actual = (Get-FileHash -Algorithm SHA256 $zip).Hash
if ($actual -ne $expectedSha256) {
    throw "checksum mismatch for $zip : expected $expectedSha256 got $actual"
}
Write-Output "[ok] checksum verified ($actual)"

$expanded = Join-Path ([System.IO.Path]::GetTempPath()) "gyanisscribe-ffmpeg-$version"
$staged = "$exe.new"
try {
    if (Test-Path $expanded) { Remove-Item -Recurse -Force $expanded }
    Expand-Archive -Path $zip -DestinationPath $expanded
    $extracted = Get-ChildItem -Path $expanded -Recurse -Filter 'ffmpeg.exe' -File | Select-Object -First 1
    if (-not $extracted) { throw "ffmpeg.exe not found inside $zip" }
    # Verify the extracted member itself, not just the archive around it.
    $memberHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $extracted.FullName).Hash
    if (($memberHash -ne $expectedExeSha256) -or ($extracted.Length -ne $expectedExeLength)) {
        throw "ffmpeg.exe inside $zip does not match the pinned binary (expected $expectedExeSha256 / $expectedExeLength bytes, got $memberHash / $($extracted.Length) bytes)"
    }
    # Stage next to the destination and swap only after the staged copy hashes correctly.
    if (Test-Path $staged) { Remove-Item -Force -LiteralPath $staged }
    Copy-Item -LiteralPath $extracted.FullName -Destination $staged -Force
    $stagedHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $staged).Hash
    if ($stagedHash -ne $expectedExeSha256) { throw "staged $staged hashes to $stagedHash, expected $expectedExeSha256" }
    Move-Item -LiteralPath $staged -Destination $exe -Force
    # The stamp records *which zip* this executable came from; the fast path re-hashes $exe.
    Set-Content -LiteralPath $stamp -Value $actual -NoNewline
} finally {
    if (Test-Path $staged) { Remove-Item -Force -LiteralPath $staged }
    if (Test-Path $expanded) { Remove-Item -Recurse -Force $expanded }
}
Write-Output "[ok] ffmpeg vendored: $exe"
