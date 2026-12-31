<#
.SYNOPSIS
    Configure and build CHARONOS with CMake + Ninja.

.DESCRIPTION
    Locates Visual Studio, Qt and FFmpeg, then configures and builds the CHRONOS target.
    Every path can be overridden with a parameter or an environment variable, so the script
    works on any machine and in CI.

.PARAMETER BuildDir
    Build directory (default: .\build).

.PARAMETER Config
    CMake build type: Release (default) or Debug.

.PARAMETER Qt
    Qt installation to use, e.g. C:\Qt\6.10.3\msvc2022_64.
    Default: $env:QT_DIR, $env:CMAKE_PREFIX_PATH, then auto-detection.

.PARAMETER FFmpeg
    FFmpeg shared dev build root (include/, lib/, bin/).
    Default: $env:FFMPEG_ROOT, then auto-detection.

.PARAMETER Configure
    Only run the CMake configure step.

.PARAMETER Tests
    Also build the console tests in tests\ (BUILD_DEV_TOOLS is already ON by default).

.PARAMETER Clean
    Delete the build directory first.

.EXAMPLE
    .\scripts\build.ps1
    .\scripts\build.ps1 -Config Debug -Qt C:\Qt\6.10.3\msvc2022_64 -FFmpeg C:\ffmpeg
#>
[CmdletBinding()]
param(
    [string]$BuildDir,
    [string]$Config = 'Release',
    [string]$Qt,
    [string]$FFmpeg,
    [switch]$Configure,
    [switch]$Tests,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) { $BuildDir = Join-Path $root 'build' }
$BuildDir = [IO.Path]::GetFullPath($BuildDir)

function Find-Cmake {
    if (Get-Command cmake -ErrorAction SilentlyContinue) { return 'cmake' }
    $candidates = @(
        (Join-Path $env:APPDATA 'Python\Python314\Scripts\cmake.exe'),
        (Join-Path $env:LOCALAPPDATA 'Programs\CMake\bin\cmake.exe'),
        'C:\Program Files\CMake\bin\cmake.exe'
    )
    foreach ($c in $candidates) { if ($c -and (Test-Path -LiteralPath $c)) { return $c } }
    throw 'CMake was not found. Install CMake 3.21+ and make sure it is on PATH.'
}

function Find-VisualStudio {
    $vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
                          -property installationPath 2>$null
        if ($vs) {
            $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
            if (Test-Path -LiteralPath $vcvars) { return $vcvars }
        }
    }
    $guess = 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
    if (Test-Path -LiteralPath $guess) { return $guess }
    throw 'Visual Studio 2022 with the C++ tools was not found.'
}

function Find-Qt {
    if ($Qt) { return $Qt }
    foreach ($env in @($env:QT_DIR, $env:CMAKE_PREFIX_PATH, $env:QTDIR)) {
        if ($env -and (Test-Path -LiteralPath (Join-Path $env 'lib/cmake/Qt6/Qt6Config.cmake'))) { return $env }
    }
    $patterns = @(
        'C:\Qt\*\msvc2022_64', 'C:\Qt\*\msvc2022_64_opengl',
        'C:\Qt\*\msvc2019_64', "$env:USERPROFILE\Qt\*\msvc2022_64",
        'C:\Qt\Tools\*\*\msvc2022_64'
    )
    foreach ($p in $patterns) {
        $hit = Get-ChildItem -Path $p -Directory -ErrorAction SilentlyContinue |
               Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'lib/cmake/Qt6/Qt6Config.cmake') } |
               Sort-Object FullName -Descending | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    throw 'Qt 6 was not found. Pass -Qt <path to the Qt kit> (e.g. C:\Qt\6.10.3\msvc2022_64).'
}

function Find-FFmpeg {
    if ($FFmpeg) { return $FFmpeg }
    foreach ($env in @($env:FFMPEG_ROOT, $env:FFMPEG_DIR)) {
        if ($env -and (Test-Path -LiteralPath (Join-Path $env 'include/libavcodec/avcodec.h'))) { return $env }
    }
    $candidates = @('C:\ffmpeg', 'C:\ffmpeg-shared', 'C:\dev\ffmpeg', 'C:\tools\ffmpeg')
    foreach ($c in $candidates) {
        if ((Test-Path -LiteralPath (Join-Path $c 'include/libavcodec/avcodec.h')) -and
            (Test-Path -LiteralPath (Join-Path $c 'lib'))) { return $c }
    }
    throw 'FFmpeg was not found. Pass -FFmpeg <path> to a shared dev build (include/, lib/, bin/).'
}

function Find-Ninja {
    if ($env:NINJA -and (Test-Path -LiteralPath $env:NINJA)) { return $env:NINJA }
    $cmd = Get-Command ninja -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $patterns = @(
        "$env:APPDATA\Python\Python*\Scripts\ninja.exe",
        "$env:LOCALAPPDATA\Programs\Python\Python*\Scripts\ninja.exe",
        'C:\Program Files\Microsoft Visual Studio\2022\*\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe',
        'C:\Program Files\CMake\bin\ninja.exe'
    )
    foreach ($p in $patterns) {
        $hit = Get-ChildItem -Path $p -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    return $null
}

$cmake  = Find-Cmake
$vcvars = Find-VisualStudio
$qtPath = Find-Qt
$ffPath = Find-FFmpeg
$ninja  = Find-Ninja

Write-Host "CMake    : $cmake"
Write-Host "Qt       : $qtPath"
Write-Host "FFmpeg   : $ffPath"
if ($ninja) { Write-Host "Ninja    : $ninja" } else { Write-Host "Ninja    : not found (CMake will look on PATH)" }
Write-Host "Build dir: $BuildDir ($Config)"
Write-Host ''

if ($Clean -and (Test-Path -LiteralPath $BuildDir)) {
    Write-Host "Removing $BuildDir"
    Remove-Item -LiteralPath $BuildDir -Recurse -Force
}

$configureArgs = @(
    '-S', $root,
    '-B', $BuildDir,
    '-G', 'Ninja',
    "-DCMAKE_BUILD_TYPE=$Config",
    "-DCMAKE_PREFIX_PATH=$qtPath",
    "-DFFMPEG_ROOT=$ffPath"
)
if ($env:CHARONOS_REPOSITORY) { $configureArgs += "-DCHARONOS_REPOSITORY=$env:CHARONOS_REPOSITORY" }
if ($ninja) { $configureArgs += "-DCMAKE_MAKE_PROGRAM=$ninja" }

# vcvars64 must be sourced in the same shell as the build; cmd.exe is the simplest way.
$buildScript = Join-Path ([IO.Path]::GetTempPath()) ('charonos-build-' + [guid]::NewGuid().ToString('N') + '.cmd')
$lines = @()
$lines += "@echo off"
$lines += "call `"$vcvars`" >nul"
$lines += "`"$cmake`" " + (($configureArgs | ForEach-Object { '"' + ($_ -replace '"', '\"') + '"' }) -join ' ')
if (-not $Configure) {
    $lines += "if errorlevel 1 exit /b 1"
    $lines += "`"$cmake`" --build `"$BuildDir`" --config $Config"
    if ($Tests) { $lines += "if errorlevel 1 exit /b 1" }
}
$lines += "exit /b %errorlevel%"
Set-Content -LiteralPath $buildScript -Value $lines -Encoding ASCII

try {
    & cmd.exe /c "`"$buildScript`""
    if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE." }
} finally {
    Remove-Item -LiteralPath $buildScript -Force -ErrorAction SilentlyContinue
}

if (-not $Configure) {
    $exe = Join-Path $BuildDir 'CHARONOS.exe'
    if (-not (Test-Path -LiteralPath $exe)) { throw "Build finished but $exe is missing." }
    Write-Host ''
    Write-Host "OK: $exe"
}