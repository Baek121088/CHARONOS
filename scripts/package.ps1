<#
.SYNOPSIS
    Build the unsigned Windows x64 installer for CHARONOS.

.DESCRIPTION
    1. Builds the Release configuration (unless -SkipBuild).
    2. Stages a clean application directory: CHARONOS.exe, charonos-mcp.exe, the Qt runtime and
       plugins (windeployqt), the embedded Python runtime for plugins (bundle_python.py),
       the FFmpeg DLLs, the Korean Qt translation and documentation.
    3. Compiles installer\CHARONOS.iss with Inno Setup 6.
    4. Writes dist\CHARONOS-Setup-x64.exe and dist\SHA256SUMS.txt.

    The installer is unsigned by design; Windows SmartScreen will warn about an unknown
    publisher. See SECURITY.md and the README.

.PARAMETER BuildDir
    Build directory (default: .\build).

.PARAMETER OutputDir
    Where the installer and checksums are written (default: .\dist).

.PARAMETER Qt
    Qt installation (default: $env:QT_DIR, then auto-detection).

.PARAMETER FFmpeg
    FFmpeg shared dev build root (default: $env:FFMPEG_ROOT, then auto-detection).

.PARAMETER ISCC
    Inno Setup compiler (default: $env:ISCC, then auto-detection).

.PARAMETER SkipBuild
    Reuse the existing build output.

.EXAMPLE
    .\scripts\package.ps1
#>
[CmdletBinding()]
param(
    [string]$BuildDir,
    [string]$OutputDir,
    [string]$Qt,
    [string]$FFmpeg,
    [string]$ISCC,
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir)  { $BuildDir  = Join-Path $root 'build' }
if (-not $OutputDir) { $OutputDir = Join-Path $root 'dist' }
$BuildDir  = [IO.Path]::GetFullPath($BuildDir)
$OutputDir = [IO.Path]::GetFullPath($OutputDir)
$stage     = Join-Path $BuildDir 'stage'

function Find-Qt {
    if ($Qt) { return $Qt }
    foreach ($e in @($env:QT_DIR, $env:CMAKE_PREFIX_PATH, $env:QTDIR)) {
        if ($e -and (Test-Path -LiteralPath (Join-Path $e 'bin/windeployqt.exe'))) { return $e }
    }
    $patterns = @('C:\Qt\*\msvc2022_64', 'C:\Qt\*\msvc2022_64_opengl', 'C:\Qt\*\msvc2019_64')
    foreach ($p in $patterns) {
        $hit = Get-ChildItem -Path $p -Directory -ErrorAction SilentlyContinue |
               Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'bin/windeployqt.exe') } |
               Sort-Object FullName -Descending | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    throw 'Qt was not found. Pass -Qt <path to the Qt kit>.'
}

function Find-FFmpeg {
    if ($FFmpeg) { return $FFmpeg }
    foreach ($e in @($env:FFMPEG_ROOT, $env:FFMPEG_DIR)) {
        if ($e -and (Test-Path -LiteralPath (Join-Path $e 'bin'))) { return $e }
    }
    foreach ($c in @('C:\ffmpeg', 'C:\ffmpeg-shared', 'C:\dev\ffmpeg', 'C:\tools\ffmpeg')) {
        if (Test-Path -LiteralPath (Join-Path $c 'bin')) { return $c }
    }
    throw 'FFmpeg was not found. Pass -FFmpeg <path to a shared build>.'
}

function Find-ISCC {
    if ($ISCC) { return $ISCC }
    foreach ($e in @($env:ISCC)) { if ($e -and (Test-Path -LiteralPath $e)) { return $e } }
    if (Get-Command ISCC -ErrorAction SilentlyContinue) { return 'ISCC' }
    $candidates = @(
        "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe",
        "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        'C:\Program Files\Inno Setup 6\ISCC.exe'
    )
    foreach ($c in $candidates) { if ($c -and (Test-Path -LiteralPath $c)) { return $c } }
    throw 'Inno Setup 6 was not found (ISCC.exe). Install it from https://jrsoftware.org/isinfo.php.'
}

$qtPath   = Find-Qt
$ffPath   = Find-FFmpeg
$iscc     = Find-ISCC
$windeploy = Join-Path $qtPath 'bin\windeployqt.exe'
$version  = ([regex]::Match((Get-Content (Join-Path $root 'CMakeLists.txt') -Raw), 'project\(\w+ VERSION ([\d.]+)')).Groups[1].Value
if (-not $version) { throw 'Cannot read the version from CMakeLists.txt.' }

Write-Host "Version  : $version"
Write-Host "Qt       : $qtPath"
Write-Host "FFmpeg   : $ffPath"
Write-Host "Inno     : $iscc"
Write-Host "Stage    : $stage"
Write-Host ''

# --- 1. build -------------------------------------------------------------
if (-not $SkipBuild) {
    & (Join-Path $PSScriptRoot 'build.ps1') -BuildDir $BuildDir -Qt $qtPath -FFmpeg $ffPath
    if ($LASTEXITCODE -ne 0) { throw 'build.ps1 failed.' }
}

$exe = Join-Path $BuildDir 'CHARONOS.exe'
if (-not (Test-Path -LiteralPath $exe)) { throw "Release build not found: $exe" }

$appVersion = (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion
if ($appVersion -notlike "$version*") {
    Write-Warning "CHARONOS.exe reports version '$appVersion', CMake says '$version'."
}

# --- 2. stage -------------------------------------------------------------
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Path $stage | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stage 'translations') | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stage 'docs') | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stage 'licenses') | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stage 'sdk') | Out-Null

Copy-Item -LiteralPath $exe -Destination $stage
$sdk = Join-Path $PSScriptRoot '..\sdk'
if (Test-Path -LiteralPath $sdk) {
    Copy-Item -LiteralPath (Join-Path $sdk 'charonos') -Destination (Join-Path $stage 'sdk') -Recurse
    Copy-Item -LiteralPath (Join-Path $sdk 'examples') -Destination (Join-Path $stage 'sdk') -Recurse
}
$officialPlugins = Join-Path $root 'plugins\official'
if (Test-Path -LiteralPath $officialPlugins) {
    New-Item -ItemType Directory -Force -Path (Join-Path $stage 'plugins') | Out-Null
    Copy-Item -LiteralPath $officialPlugins -Destination (Join-Path $stage 'plugins\official') -Recurse
}
# The Maya side (tools\maya): the CHARONOS plug-in for Maya and its one-click USD exporter.
$mayaTools = Join-Path $root 'tools\maya'
if (Test-Path -LiteralPath $mayaTools) {
    $mayaStage = Join-Path $stage 'tools\maya'
    New-Item -ItemType Directory -Force -Path $mayaStage | Out-Null
    Get-ChildItem -LiteralPath $mayaTools -Filter '*.py' -File | Copy-Item -Destination $mayaStage
}
$mcp = Join-Path $BuildDir 'charonos-mcp.exe'
if (Test-Path -LiteralPath $mcp) { Copy-Item -LiteralPath $mcp -Destination $stage }

Write-Host 'Running windeployqt...'
& $windeploy --release --compiler-runtime --no-translations --dir "$stage" "$exe"
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed for $exe." }

# Image formats beyond Qt's built-in ones (TIFF export, TIF / WebP / TGA import) come from the
# Qt Image Formats add-on. windeployqt copies whatever the Qt kit has; when the kit lacks the
# add-on, take the plugins from $env:CHARONOS_QT_IMAGEFORMATS or the add-on installed next to the
# work tree (aqt install-qt ... -m qtimageformats --outputdir <work>\Reference\qt-addons). Same Qt
# version and kit only: a plugin from another Qt version does not load.
$imageFormats = Join-Path $stage 'imageformats'
New-Item -ItemType Directory -Force -Path $imageFormats | Out-Null
$needed = @('qtiff.dll', 'qwebp.dll', 'qtga.dll')
$kitName = Split-Path -Leaf $qtPath
$qtVersion = Split-Path -Leaf (Split-Path -Parent $qtPath)
$extraDirs = @(
    (Join-Path $qtPath 'plugins\imageformats'),
    $env:CHARONOS_QT_IMAGEFORMATS,
    (Join-Path $root "..\..\Reference\qt-addons\$qtVersion\$kitName\plugins\imageformats")
) | Where-Object { $_ }
foreach ($dll in $needed) {
    if (Test-Path -LiteralPath (Join-Path $imageFormats $dll)) { continue }
    $from = $extraDirs | ForEach-Object { Join-Path $_ $dll } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ($from) { Copy-Item -LiteralPath $from -Destination $imageFormats -Force; Write-Host "Image format: $from" }
}
foreach ($dll in $needed) {
    if (-not (Test-Path -LiteralPath (Join-Path $imageFormats $dll))) {
        throw "Qt image format plugin $dll is missing (TIFF / WebP / TGA would not work). Install the Qt Image Formats add-on for Qt $qtVersion $kitName (aqt install-qt windows desktop $qtVersion win64_$kitName -m qtimageformats) or set CHARONOS_QT_IMAGEFORMATS."
    }
}

# Headless MCP (`CHARONOS.exe --mcp-stdio`) uses Qt's offscreen platform. windeployqt only
# copies the Windows plugin, so add offscreen explicitly or the bridge's headless fallback hangs.
$offscreen = Join-Path $qtPath 'plugins\platforms\qoffscreen.dll'
if (Test-Path -LiteralPath $offscreen) {
    $platforms = Join-Path $stage 'platforms'
    New-Item -ItemType Directory -Force -Path $platforms | Out-Null
    Copy-Item -LiteralPath $offscreen -Destination $platforms -Force
} else {
    Write-Warning "qoffscreen.dll not found under $qtPath; headless MCP will fall back to a window."
}

# Microsoft Visual C++ runtime (app-local). CHARONOS.exe, Qt and the bundled Python need
# vcruntime140*.dll / msvcp140*.dll; without them the app does not start on PCs that never got the
# Visual C++ Redistributable. The per-user installer cannot run vc_redist (it needs admin), so the
# redistributable DLLs from Visual Studio's VC\Redist\MSVC\<version>\x64\Microsoft.VC14x.CRT
# folder go next to CHARONOS.exe, as Microsoft allows for app-local deployment.
function Find-VcRuntime {
    $roots = @()
    if ($env:VCToolsRedistDir) { $roots += $env:VCToolsRedistDir }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path -LiteralPath $vswhere) {
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($vs) {
            $roots += Get-ChildItem -Path (Join-Path $vs 'VC\Redist\MSVC') -Directory -ErrorAction SilentlyContinue |
                      Where-Object { $_.Name -match '^\d+(\.\d+)+$' } |
                      Sort-Object { [version]$_.Name } -Descending | ForEach-Object { $_.FullName }
        }
    }
    foreach ($r in $roots) {
        $crt = Get-ChildItem -Path (Join-Path $r 'x64') -Directory -Filter 'Microsoft.VC14*.CRT' -ErrorAction SilentlyContinue |
               Sort-Object Name -Descending | Select-Object -First 1
        if ($crt -and (Test-Path -LiteralPath (Join-Path $crt.FullName 'vcruntime140.dll'))) { return $crt.FullName }
    }
    throw 'The Visual C++ runtime (VC\Redist\MSVC\<version>\x64\Microsoft.VC14x.CRT) was not found. Install the "MSVC v143 - VS 2022 C++ x64/x86 build tools" component.'
}
$vcCrt = Find-VcRuntime
Write-Host "VC++ runtime: $vcCrt"
Get-ChildItem -LiteralPath $vcCrt -Filter '*.dll' -File | Copy-Item -Destination $stage -Force
foreach ($dll in @('vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $stage $dll))) { throw "VC++ runtime incomplete: $dll is missing from the stage." }
}

# Embedded Python runtime for plugins. CHARONOS.exe imports python3XY.dll at start-up when it
# was built with CHARONOS_PYTHON, so without this the app does not start on PCs that lack that
# exact Python. Bundle the runtime from the interpreter the build used (scripts\bundle_python.py).
$exeText = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($exe))
$pyImport = [regex]::Match($exeText, '(?i)python3\d+\.dll')
if ($pyImport.Success) {
    $cache = Join-Path $BuildDir 'CMakeCache.txt'
    $pyLine = Select-String -LiteralPath $cache -Pattern '^_?Python3_EXECUTABLE:[A-Z]+=(.+)$' |
        Select-Object -First 1
    if (-not $pyLine) { throw "CHARONOS.exe imports $($pyImport.Value) but $cache names no Python3_EXECUTABLE." }
    $buildPython = $pyLine.Matches[0].Groups[1].Value.Trim()
    Write-Host "Bundling Python runtime from $buildPython..."
    & $buildPython -I (Join-Path $PSScriptRoot 'bundle_python.py') $stage
    if ($LASTEXITCODE -ne 0) { throw 'bundle_python.py failed.' }
    if (-not (Test-Path -LiteralPath (Join-Path $stage $pyImport.Value))) {
        throw "Bundled Python does not match the build: $($pyImport.Value) is missing from the stage."
    }
}

# FFmpeg runtime
Get-ChildItem -LiteralPath (Join-Path $ffPath 'bin') -Filter '*.dll' -ErrorAction SilentlyContinue |
    Copy-Item -Destination $stage
$ffmpegExe = Join-Path $ffPath 'bin\ffmpeg.exe'
if (Test-Path -LiteralPath $ffmpegExe) { Copy-Item -LiteralPath $ffmpegExe -Destination $stage }

# yt-dlp for the optional video downloader (bundled next to CHARONOS.exe).
$ytDlp = Join-Path $root 'tools\yt-dlp\yt-dlp.exe'
if (Test-Path -LiteralPath $ytDlp) { Copy-Item -LiteralPath $ytDlp -Destination $stage }

# Qt's own localized strings, used by the app for Qt's built-in dialogs
foreach ($qm in @('qtbase_ko.qm', 'qtbase_ja.qm', 'qtbase_zh_CN.qm')) {
    $qtQm = Join-Path $qtPath "translations\$qm"
    if (Test-Path -LiteralPath $qtQm) { Copy-Item -LiteralPath $qtQm -Destination (Join-Path $stage 'translations') }
}

Copy-Item -LiteralPath (Join-Path $root 'res\app.png') -Destination $stage
Copy-Item -LiteralPath (Join-Path $root 'docs\USER-GUIDE.html') -Destination (Join-Path $stage 'docs')
Copy-Item -LiteralPath (Join-Path $root 'docs\PLUGIN_GUIDE.html') -Destination (Join-Path $stage 'docs')
Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination (Join-Path $stage 'licenses\CHARONOS-MIT.txt')
Copy-Item -LiteralPath (Join-Path $root 'THIRD-PARTY-NOTICES.md') -Destination (Join-Path $stage 'licenses')
$lgpl = Join-Path $root 'licenses'
if (Test-Path -LiteralPath $lgpl) {
    Get-ChildItem -LiteralPath $lgpl -File | Copy-Item -Destination (Join-Path $stage 'licenses')
}
if (Test-Path -LiteralPath (Join-Path $ffPath 'LICENSE.txt')) {
    Copy-Item -LiteralPath (Join-Path $ffPath 'LICENSE.txt') -Destination (Join-Path $stage 'licenses\FFmpeg-GPL-3.0.txt') -Force
}

$fileCount = (Get-ChildItem -LiteralPath $stage -Recurse -File | Measure-Object).Count
Write-Host "Staged $fileCount files."

# Manifest of exactly what this version installs (relative paths, forward slashes). The
# installer ships it as installed-files.txt and uses it after a successful update to remove
# files from the previous version that are no longer part of CHARONOS (obsolete DLLs/exes),
# without ever deleting the whole directory or touching user data (which lives elsewhere).
$manifest = Join-Path $stage 'installed-files.txt'
$manifestFiles = Get-ChildItem -LiteralPath $stage -Recurse -File |
    ForEach-Object { $_.FullName.Substring($stage.Length + 1).Replace('\', '/') } |
    Sort-Object
Set-Content -LiteralPath $manifest -Value $manifestFiles -Encoding ascii
Write-Host "Manifest : $manifest ($($manifestFiles.Count) files)"

# --- 3. installer ---------------------------------------------------------
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$setup = Join-Path $OutputDir 'CHARONOS-Setup-x64.exe'
if (Test-Path -LiteralPath $setup) { Remove-Item -LiteralPath $setup -Force }

Write-Host 'Compiling the installer...'
& $iscc "/DPackageDir=$stage" "/DVersion=$version" "/DOutputDir=$OutputDir" (Join-Path $root 'installer\CHARONOS.iss')
if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed with exit code $LASTEXITCODE." }
if (-not (Test-Path -LiteralPath $setup)) { throw "Installer not produced: $setup" }

# --- 4. checksums ---------------------------------------------------------
$sha = (Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash.ToLowerInvariant()
$lines = @(
    "# CHARONOS $version - SHA-256 checksums",
    "# Verify with: Get-FileHash .\CHARONOS-Setup-x64.exe -Algorithm SHA256",
    "",
    "$sha  CHARONOS-Setup-x64.exe"
)
Set-Content -LiteralPath (Join-Path $OutputDir 'SHA256SUMS.txt') -Value $lines -Encoding ascii

Write-Host ''
Write-Host 'Done.'
Write-Host "  Installer : $setup  ($([math]::Round((Get-Item $setup).Length / 1MB, 1)) MB)"
Write-Host "  SHA-256   : $sha"
Write-Host "  Checksums : $(Join-Path $OutputDir 'SHA256SUMS.txt')"
Write-Host ''
Write-Host 'The installer is unsigned by design; SmartScreen will show an unknown-publisher warning.'