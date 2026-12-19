# Packages the Windows build: portable directory + zip + NSIS installer.
# Keep this file ASCII-only: Windows PowerShell 5.1 reads .ps1 as the ANSI codepage unless a BOM is
# present, so Chinese comments here would garble the script body.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\WindowsPackage.ps1
#
# Version comes from project(... VERSION) in CMakeLists.txt -- the single source, not repeated here.

$ErrorActionPreference = 'Stop'
$repoRoot = (Split-Path -Parent $PSScriptRoot)
Set-Location $repoRoot
# .NET file APIs below resolve relative paths against the process working directory, which
# PowerShell does not move on Set-Location: when the script is invoked from another directory a
# relative $stage silently wrote LICENSE.txt and install-manifest.txt into the caller's folder.
# Pin everything the script hands to .NET or a child process to this checkout's absolute root.

$QtDir = if ($env:QTDIR) { $env:QTDIR } else { 'G:\Tools\Qt\6.12.0\msvc2022_64' }
$Nsis  = if ($env:MAKENSIS) { $env:MAKENSIS } else { 'G:\Tools\NSIS\makensis.exe' }
# Both tools are required: no installer and no Qt deployment means no package at all. A missing
# tool used to end as a green [skip] with a half-built dist folder, which looked like a release.
if (-not (Test-Path -LiteralPath $Nsis -PathType Leaf)) { throw "NSIS (makensis.exe) not found at $Nsis -- install NSIS 3 or set MAKENSIS" }

# Version regex instead of a whole-line whitespace split: comments or extra spacing around
# project(... VERSION) must not shift the token index and silently produce a wrong version.
$projectText = Get-Content -Raw -Encoding utf8 'CMakeLists.txt'
$versionMatch = [regex]::Match($projectText, '(?im)^\s*project\s*\(\s*GyanisScribe\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)')
if (-not $versionMatch.Success) { throw 'cannot read version from project(GyanisScribe VERSION x.y.z) in CMakeLists.txt' }
$version = $versionMatch.Groups[1].Value
Write-Output "[info] version $version"

$stage = Join-Path $repoRoot "dist\GyanisScribe-$version-win64"
$bin   = Join-Path $repoRoot 'build\release\bin'
$exe   = Join-Path $bin 'GyanisScribe.exe'

# Always build: the staged package must be the artifact the tests just ran against.
# A conditional build here shipped a stale exe once already (ninja no-ops when nothing changed,
# and the same call runs ctest, so packaging is gated by the test suite).
& cmd /c "scripts\WindowsBuild.bat release"
if ($LASTEXITCODE -ne 0) { throw 'release build failed' }

# Freshness gate: a release build that only refreshed the exe can leave an old .qm (or the other
# way round) and the package used to ship it silently. .qm must be produced from the current .ts
# and the current sources, and the exe must be at least as new as every source; equal timestamps
# are allowed.
function Get-NewestWriteTimeUtc([string[]]$paths) {
    $newest = [datetime]::MinValue
    foreach ($path in $paths) {
        foreach ($item in (Get-ChildItem -Path $path -File -Recurse -ErrorAction Stop)) {
            if ($item.LastWriteTimeUtc -gt $newest) { $newest = $item.LastWriteTimeUtc }
        }
    }
    return $newest
}
$translationSources = @(Get-ChildItem 'src/Gui/translations' -Filter '*.ts' -File -ErrorAction Stop)
if ($translationSources.Count -eq 0) { throw 'no .ts translation sources under src/Gui/translations' }
$translations = Join-Path $bin 'translations'
$newestTranslationSource = ($translationSources | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1).LastWriteTimeUtc
$newestCodeSource = Get-NewestWriteTimeUtc @('src')
foreach ($ts in $translationSources) {
    $qm = Join-Path $translations ($ts.BaseName + '.qm')
    if (-not (Test-Path $qm) -or (Get-Item $qm).Length -le 0) {
        throw "language pack $($ts.BaseName).qm missing or empty under $translations (lrelease did not run)"
    }
    if ((Get-Item $qm).LastWriteTimeUtc -lt $ts.LastWriteTimeUtc) {
        throw "language pack $($ts.BaseName).qm is older than $($ts.Name): rebuild with DeployTranslations/lrelease"
    }
    if ((Get-Item $qm).LastWriteTimeUtc -lt $newestCodeSource) {
        throw "language pack $($ts.BaseName).qm is older than the newest source under src ($newestCodeSource UTC): rebuild with DeployTranslations/lrelease"
    }
}
if (-not (Test-Path $exe)) { throw "built executable missing at $exe" }
if ((Get-Item $exe).LastWriteTimeUtc -lt $newestCodeSource) {
    throw "built executable $exe is older than the newest source under src ($newestCodeSource UTC): the release build is stale"
}
if ((Get-Item $exe).Length -le 0) { throw "built executable is empty at $exe" }
Write-Output '[ok] built exe and .qm are newer than their sources'

if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $stage 'docs') | Out-Null

# The package has to run on a machine where the user installed nothing else: Qt runtime, ffmpeg,
# the OCR models and the ONNX Runtime all travel inside it. A missing piece is an error here,
# never a silent skip -- a package that builds but cannot record or recognise is worse than no package.
Copy-Item $exe $stage -Force
Copy-Item 'README.md' $stage -Force
if (-not (Test-Path 'LICENSE.txt')) { throw 'LICENSE.txt missing: the installer must carry the end-user license' }
# NSIS decodes the license file with the system ANSI codepage unless it starts with a BOM.
# The repo LICENSE.txt is BOM-less UTF-8, so an as-is copy turns the Chinese license page into
# mojibake. Stage a BOM-prefixed UTF-8 copy with CRLF, which NSIS reads as Unicode text.
$licenseText = (Get-Content -Raw -Encoding utf8 'LICENSE.txt') -replace '\r?\n', "`r`n"
$licenseUtf8Bom = New-Object System.Text.UTF8Encoding($true)
[System.IO.File]::WriteAllText((Join-Path $stage 'LICENSE.txt'), $licenseText, $licenseUtf8Bom)
# The license texts are vendored in the repo, so this call is a repair, not a download step: it only
# re-fetches a file that is absent or is not the license (a failed fetch once left a 14-byte
# "404: Not Found" page in the folder, and it copied just as prettily as the real text).
& (Join-Path $PSScriptRoot 'FetchLicenses.ps1')
if ($LASTEXITCODE -ne 0) { throw "FetchLicenses.ps1 failed with exit code $LASTEXITCODE" }
if (-not (Test-Path 'licenses')) { throw 'licenses/ missing: third-party license texts must ship with the package' }
Copy-Item -Recurse -Force 'licenses' (Join-Path $stage 'licenses')

# Only the user-facing reference pages travel with the product; the internal documents
# (the UI style guide, the development notes and the roadmap) stay in the repository --
# shipping them gave the reader nothing it could act on and left the manual behind.
foreach ($document in 'UserGuide.md', 'OcrBackends.md', 'ThirdPartyLicenses.md') {
    Copy-Item (Join-Path 'docs' $document) (Join-Path $stage 'docs') -Force
}

& (Join-Path $PSScriptRoot 'FetchFfmpeg.ps1')
if ($LASTEXITCODE -ne 0) { throw "FetchFfmpeg.ps1 failed with exit code $LASTEXITCODE" }
$ffmpegExe = Join-Path (Join-Path 'vendor' 'Ffmpeg') 'ffmpeg.exe'
if (-not (Test-Path $ffmpegExe)) { throw "bundled ffmpeg missing at $ffmpegExe" }
Copy-Item $ffmpegExe $stage -Force
Write-Output '[ok] ffmpeg staged next to the executable'

# Ocr looks for <application directory>/ppocr before the user data folder, and loads
# onnxruntime.dll from the application directory, so shipping both here is what makes
# recognition work straight after installation.
$modelSource = Join-Path 'vendor' 'PpocrModels'
foreach ($required in 'PP-OCRv6_det_small.onnx', 'PP-OCRv6_rec_small.onnx', 'ppocrv6_dict.txt') {
    if (-not (Test-Path (Join-Path $modelSource $required))) { throw "OCR model $required missing under $modelSource" }
}
New-Item -ItemType Directory -Force -Path (Join-Path $stage 'ppocr') | Out-Null
Copy-Item (Join-Path $modelSource '*.onnx') (Join-Path $stage 'ppocr') -Force
Copy-Item (Join-Path $modelSource 'ppocrv6_dict.txt') (Join-Path $stage 'ppocr') -Force
$ortDll = Join-Path 'vendor\OnnxRuntime\bin' 'onnxruntime.dll'
if (-not (Test-Path $ortDll)) { throw "ONNX Runtime DLL missing at $ortDll" }
Copy-Item $ortDll $stage -Force
Write-Output '[ok] OCR runtime and models staged'

# The language packs are a build product (DeployTranslations runs lrelease). Without them the
# packaged app exposes the language setting but can never honour it. Freshness was proven above:
# every .ts has a non-empty .qm that is not older than it.
Copy-Item -Recurse -Force $translations (Join-Path $stage 'translations')
Write-Output '[ok] language packs staged'

$winDeployQt = Join-Path $QtDir 'bin\windeployqt.exe'
if (-not (Test-Path $winDeployQt)) { throw "windeployqt not found under $QtDir (set QTDIR)" }
# windeployqt deploys the Qt DLLs the binary imports, but NOT plugins: --no-plugins leaves plugin
# selection entirely to packaging/qt-plugins.txt, the same list src/CMakeLists.txt deploys into the
# dev tree. A windeployqt default run copied every plugin type it ships (7 SQL drivers, 10 image
# formats, touch/style/icon engines), which is neither the dev tree nor a reviewed list.
& $winDeployQt --release --no-translations --no-plugins --svg --network (Join-Path $stage 'GyanisScribe.exe')
if ($LASTEXITCODE -ne 0) { throw 'windeployqt failed' }

# Single explicit Qt plugin list -> stage root layout (<stage>/<type>/<name>.dll), then validate
# both directions: every listed plugin is staged non-empty, and no other Qt plugin file is staged.
$pluginManifest = Join-Path $PSScriptRoot '..\packaging\qt-plugins.txt'
if (-not (Test-Path $pluginManifest)) { throw "Qt plugin manifest missing at $pluginManifest" }
$pluginEntries = @(Get-Content -Encoding ascii $pluginManifest | Where-Object { $_.Trim() -ne '' -and -not $_.TrimStart().StartsWith('#') } | ForEach-Object { $_.Trim() })
if ($pluginEntries.Count -eq 0) { throw "Qt plugin manifest $pluginManifest is empty" }
$expectedPlugins = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
foreach ($entry in $pluginEntries) {
    if ($entry -notmatch '^[a-z0-9]+/[A-Za-z0-9_]+$') { throw "invalid Qt plugin manifest entry: $entry" }
    if (-not $expectedPlugins.Add($entry)) { throw "duplicate Qt plugin manifest entry: $entry" }
    $type = Split-Path $entry -Parent
    $name = Split-Path $entry -Leaf
    $source = Join-Path (Join-Path $QtDir 'plugins') (Join-Path $type ($name + '.dll'))
    if (-not (Test-Path $source) -or (Get-Item $source).Length -le 0) {
        throw "Qt plugin $entry listed in packaging/qt-plugins.txt is missing or empty under $QtDir\plugins"
    }
    $destinationDir = Join-Path $stage $type
    New-Item -ItemType Directory -Force -Path $destinationDir | Out-Null
    $destination = Join-Path $destinationDir ($name + '.dll')
    Copy-Item $source $destination -Force
    if (-not (Test-Path $destination) -or (Get-Item $destination).Length -ne (Get-Item $source).Length) {
        throw "staged Qt plugin $entry does not match its source $source"
    }
}
# Plugin directories in a windeployqt layout. windeployqt still drops some plugins next to the ones
# we copy (Qt's own dependencies), so any *.dll here that is not listed in packaging/qt-plugins.txt
# is pruned, and anything not plugin-like left behind is an error. The single list wins.
$pluginTypeDirs = @('platforms', 'styles', 'iconengines', 'imageformats', 'sqldrivers', 'tls', 'networkinformation', 'generic')
$stageRoot = (Resolve-Path $stage).Path
$stagedPlugins = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
$prunedPlugins = 0
foreach ($typeDir in $pluginTypeDirs) {
    $dir = Join-Path $stage $typeDir
    if (-not (Test-Path $dir)) { continue }
    foreach ($file in @(Get-ChildItem $dir -File -Recurse)) {
        $relative = $file.FullName.Substring($stageRoot.Length + 1) -replace '\\', '/'
        $entry = $null
        if ($relative -match '^(?<entry>[^/]+/[^/]+)\.dll$') { $entry = $Matches['entry'] }
        if ($null -eq $entry -or -not $expectedPlugins.Contains($entry)) {
            if ($file.Extension -ieq '.dll') {
                Remove-Item -LiteralPath $file.FullName -Force
                $prunedPlugins++
                continue
            }
            throw "unexpected file in Qt plugin directory $dir : $relative"
        }
        [void]$stagedPlugins.Add($entry)
    }
}
foreach ($entry in $expectedPlugins) {
    if (-not $stagedPlugins.Contains($entry)) { throw "Qt plugin $entry is listed but missing from $stage" }
}
if ($prunedPlugins -gt 0) { Write-Output "[ok] pruned $prunedPlugins plugin file(s) that windeployqt added but packaging/qt-plugins.txt does not list" }
foreach ($qtModule in 'Core', 'Gui', 'Widgets', 'Svg', 'Network', 'PrintSupport', 'Sql') {
    $qtDll = Join-Path $stage ("Qt6$qtModule.dll")
    if (-not (Test-Path $qtDll) -or (Get-Item $qtDll).Length -le 0) { throw "windeployqt did not stage required Qt module Qt6$qtModule.dll" }
}
Write-Output "[ok] staged exactly $($pluginEntries.Count) Qt plugins from packaging/qt-plugins.txt"

# Ship the VC runtime app-local. The executable imports MSVCP140.dll / VCRUNTIME140.dll (+ _1, _2),
# and those are not part of the Windows base image: without them the packaged app only starts on a
# machine where somebody already installed the redistributable, which is exactly what "install and
# use, nothing else to fetch" rules out. --compiler-runtime does not copy them with this Qt build
# (measured: it lands Qt modules only), so they are copied from the toolchain's own redist folder.
# The application directory is searched before the system one, so these are what the loader picks.
# The Universal CRT (api-ms-win-crt-*) is not repeated here: Windows 10/11 supplies it.
$crtSource = if ($env:VCToolsRedistDir) {
    Join-Path $env:VCToolsRedistDir 'onecore\x64\Microsoft.VC145.CRT'
} else {
    $vcVars = if ($env:VCVARS) { $env:VCVARS } else { 'G:\Tools\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat' }
    $vcRoot = Split-Path (Split-Path (Split-Path $vcVars -Parent) -Parent) -Parent
    # Version-like folder names only: Redist\MSVC also holds a 'v145' symlink, which sorts last as
    # text but is not a toolchain version -- picking it produced "vcruntime140.dll missing".
    $redist = Get-ChildItem (Join-Path $vcRoot 'Redist\MSVC') -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^\d+\.\d+' } | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
    if (-not $redist) { throw "no VC redist under $(Join-Path $vcRoot 'Redist\MSVC'): set VCToolsRedistDir or VCVARS to a toolchain that ships one" }
    Join-Path $redist.FullName 'onecore\x64\Microsoft.VC145.CRT'
}
foreach ($name in 'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll') {
    $source = Join-Path $crtSource $name
    # A missing one is an error, never a skip: shipping five DLLs or four makes the difference
    # between "starts anywhere" and "starts only on a developer box".
    if (-not (Test-Path $source)) { throw "VC runtime $name missing under $crtSource" }
    Copy-Item $source $stage -Force
}
Write-Output "[ok] VC runtime staged app-local from $crtSource"

# The staged folder has to run on a machine where the user installed nothing -- that is the whole
# claim of "self-contained", and a developer box cannot show it: with the normal PATH a missing Qt
# runtime DLL is quietly satisfied by the Qt install here. So narrow PATH to the system directory
# and drop the Qt hints, then require both the app and the bundled ffmpeg to still run. A missing
# dependency then fails as a launch error (0xc0000135) instead of shipping.
Push-Location $stage
try {
    $savedPath    = $env:PATH
    $savedQtDir   = $env:QTDIR
    $savedPlugins = $env:QT_PLUGIN_PATH
    $savedQpa     = $env:QT_QPA_PLATFORM_PLUGIN_PATH
    $savedSkipHotkeys = $env:GYANISSCRIBE_SELFTEST_SKIP_HOTKEYS
    try {
        $env:PATH = (Join-Path $env:SystemRoot 'System32')
        Remove-Item Env:QTDIR, Env:QT_PLUGIN_PATH, Env:QT_QPA_PLATFORM_PLUGIN_PATH -ErrorAction SilentlyContinue
        # Strict --selftest exits 1 whenever a global hotkey is already taken, which on a build
        # machine (a resident copy, or another program owning the same combination) says nothing
        # about the package. This smoke only answers "does the staged folder still start with
        # every DLL it needs", so skip hotkey registration for this one run and put the variable
        # back afterwards.
        $env:GYANISSCRIBE_SELFTEST_SKIP_HOTKEYS = '1'
        & .\GyanisScribe.exe --selftest
        if ($LASTEXITCODE -ne 0) { throw "staged package failed its selftest with PATH narrowed to System32 (exit $LASTEXITCODE)" }
        & .\ffmpeg.exe -hide_banner -version 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "the ffmpeg shipped inside the package would not run (exit $LASTEXITCODE)" }
    } finally {
        $env:PATH = $savedPath
        if ($savedQtDir) { $env:QTDIR = $savedQtDir }
        if ($savedPlugins) { $env:QT_PLUGIN_PATH = $savedPlugins }
        if ($savedQpa) { $env:QT_QPA_PLATFORM_PLUGIN_PATH = $savedQpa }
        if ($null -ne $savedSkipHotkeys) {
            $env:GYANISSCRIBE_SELFTEST_SKIP_HOTKEYS = $savedSkipHotkeys
        } else {
            Remove-Item Env:GYANISSCRIBE_SELFTEST_SKIP_HOTKEYS -ErrorAction SilentlyContinue
        }
    }
} finally { Pop-Location }
Write-Output '[ok] staged package and bundled ffmpeg run with PATH narrowed to the system directory'

$zip = Join-Path $repoRoot "dist\GyanisScribe-$version-win64.zip"
# install-manifest.txt is the single list the NSIS installer and uninstaller act on: upgrade and
# uninstall delete exactly these package-owned files (never a recursive directory wipe) and leave
# anything the user put in the folder alone. It is written last, after every check above passed,
# so it names only verified files. NSIS FileRead sees ANSI, so names must be printable ASCII.
$manifestPath = Join-Path $stage 'install-manifest.txt'
if (Test-Path -LiteralPath $manifestPath) { Remove-Item -LiteralPath $manifestPath -Force }
$manifestLines = New-Object 'System.Collections.ArrayList'
$manifestSeen = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
foreach ($file in @(Get-ChildItem $stage -File -Recurse)) {
    # Backslash separators: NSIS reads this file verbatim and builds "$INSTDIR\<entry>".
    $relative = $file.FullName.Substring($stageRoot.Length + 1) -replace '/', '\'
    if ($relative -ieq 'install-manifest.txt' -or $relative -ieq 'Uninstaller.exe') { continue }
    if ([string]::IsNullOrEmpty($relative) -or $relative.StartsWith('\') -or $relative.StartsWith('/') -or $relative.Contains(':') -or $relative -match '(^|\\)\.\.?(\\|$)') {
        throw "refusing to list unsafe package path in install-manifest.txt: $relative"
    }
    if ($relative -notmatch '^[\x20-\x7E]+$') { throw "package file name is not printable ASCII, NSIS cannot list it safely: $relative" }
    if (-not $manifestSeen.Add($relative)) { throw "duplicate package path (case-insensitive): $relative" }
    [void]$manifestLines.Add($relative)
}
if ($manifestLines.Count -eq 0) { throw 'staged package is empty: nothing to list in install-manifest.txt' }
$manifestLines.Sort([System.StringComparer]::OrdinalIgnoreCase)
[System.IO.File]::WriteAllLines($manifestPath, [string[]]$manifestLines, (New-Object System.Text.ASCIIEncoding))
Write-Output "[ok] install-manifest.txt lists $($manifestLines.Count) package files"

Compress-Archive -Force -Path (Join-Path $stage '*') -DestinationPath $zip
Write-Output "[ok] zip: $zip"

# Absolute stage path: makensis resolves relative File paths against the *script's* directory
# (packaging/), not the caller's cwd, so a relative one looked for packaging/dist/... and
# aborted with "no files found" while the stage folder was plainly full.
$stageForNsis = $stageRoot -replace '\\', '/'
$ico = (Resolve-Path 'src/Gui/Resources/Brand/AppIcon.ico').Path -replace '\\', '/'
& $Nsis "/DGyanisScribeVersion=$version" "/DGyanisScribeStage=$stageForNsis" "/DGyanisScribeIco=$ico" 'packaging\GyanisScribe.nsi'
if ($LASTEXITCODE -ne 0) { throw 'makensis failed' }
Write-Output "[ok] installer: dist\GyanisScribe-$version-win64.exe"
Write-Output "[ok] package staged in $stage"
