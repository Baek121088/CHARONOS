<#
.SYNOPSIS
    Build and run CHARONOS's automated tests.

.DESCRIPTION
    Always runs the self-contained tests (layer_test, pressure_test). Tests that need a real
    media file are only run when -Media is supplied.

.PARAMETER BuildDir
    Build directory (default: .\build).

.PARAMETER Media
    A video file used by frame_verify, audio_test, playback_probe and track_test.

.PARAMETER Config
    CMake build type (default: Release).

.EXAMPLE
    .\scripts\test.ps1
    .\scripts\test.ps1 -Media C:\samples\clip.mp4
#>
[CmdletBinding()]
param(
    [string]$BuildDir,
    [string]$Media,
    [string]$Config = 'Release'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) { $BuildDir = Join-Path $root 'build' }
$BuildDir = [IO.Path]::GetFullPath($BuildDir)

$exe = Join-Path $BuildDir 'CHARONOS.exe'
if (-not (Test-Path -LiteralPath $exe)) {
    Write-Host 'No build found, building first...'
    & (Join-Path $PSScriptRoot 'build.ps1') -BuildDir $BuildDir -Config $Config
    if ($LASTEXITCODE -ne 0) { throw 'build.ps1 failed.' }
}

$results = @()
function Invoke-Test([string]$name, [string]$exePath, [string[]]$testArgs, [scriptblock]$check) {
    if (-not (Test-Path -LiteralPath $exePath)) {
        Write-Host ("SKIP  {0} (not built)" -f $name)
        $script:results += [pscustomobject]@{ Test = $name; Status = 'skipped' }
        return
    }
    Write-Host ("RUN   {0}" -f $name)
    # Native tools write diagnostics to stderr; do not let PowerShell's ErrorActionPreference
    # turn that into a terminating error before the exit code is inspected.
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $output = & $exePath @testArgs 2>&1 } finally { $ErrorActionPreference = $prevPref }
    $code = $LASTEXITCODE
    $text = ($output | Out-String)
    $ok = ($code -eq 0)
    if ($ok -and $check) { $ok = [bool](& $check $text) }
    $status = if ($ok) { 'PASS' } else { 'FAIL' }
    Write-Host ("{0}  {1}" -f $status, $name)
    if (-not $ok) {
        Write-Host $text
    } elseif ($text.Trim()) {
        Write-Host ($text.Trim() -split "`n" | Select-Object -Last 3)
    }
    $script:results += [pscustomobject]@{ Test = $name; Status = $status }
}

# --- self-contained -------------------------------------------------------
Invoke-Test 'layer_test' (Join-Path $BuildDir 'layer_test.exe') @() {
    param($text) $text -match '0 failure'
}

Invoke-Test 'update_test' (Join-Path $BuildDir 'update_test.exe') @() {
    param($text) $text -match 'all checks passed'
}

Invoke-Test 'security_test' (Join-Path $BuildDir 'security_test.exe') @() {
    param($text) $text -match 'security_test: PASS'
}

Invoke-Test 'project_load_test' (Join-Path $BuildDir 'project_load_test.exe') @() {
    param($text) $text -match 'project_load_test: PASS'
}

Invoke-Test 'timeline_fade_test' (Join-Path $BuildDir 'timeline_fade_test.exe') @() {
    param($text) $text -match 'timeline_fade_test: PASS'
}

Invoke-Test 'frame_server_test' (Join-Path $BuildDir 'frame_server_test.exe') @() {
    param($text) $text -match 'frame_server_test: PASS'
}

Invoke-Test 'resolution_test' (Join-Path $BuildDir 'resolution_test.exe') @() {
    param($text) $text -match 'resolution_test: PASS'
}

Invoke-Test 'annotation_stroke_test' (Join-Path $BuildDir 'annotation_stroke_test.exe') @('-platform', 'offscreen') {
    param($text) $text -match 'annotation_stroke_test: PASS'
}

Invoke-Test 'plugin_manifest_test' (Join-Path $BuildDir 'plugin_manifest_test.exe') @() {
    param($text) $text -match 'plugin_manifest_test: PASS'
}
Invoke-Test 'plugin_installer_test' (Join-Path $BuildDir 'plugin_installer_test.exe') @() {
    param($text) $text -match 'plugin_installer_test: PASS'
}
Invoke-Test 'plugin_lifecycle_test' (Join-Path $BuildDir 'plugin_lifecycle_test.exe') @() {
    param($text) $text -match 'plugin_lifecycle_test: PASS'
}

if (Test-Path -LiteralPath (Join-Path $BuildDir 'plugin_manager_ui_test.exe')) {
    Invoke-Test 'plugin_manager_ui_test' (Join-Path $BuildDir 'plugin_manager_ui_test.exe') @() {
        param($text) $text -match 'plugin_manager_ui_test: PASS'
    }
}

if (Test-Path -LiteralPath (Join-Path $BuildDir 'plugin_broad_api_test.exe')) {
    Invoke-Test 'plugin_broad_api_test' (Join-Path $BuildDir 'plugin_broad_api_test.exe') @() {
        param($text) $text -match 'plugin_broad_api_test: PASS'
    }
}

if (Test-Path -LiteralPath (Join-Path $BuildDir 'plugin_python_test.exe')) {
    Invoke-Test 'plugin_python_test' (Join-Path $BuildDir 'plugin_python_test.exe') @() {
        param($text) $text -match 'plugin_python_test: PASS'
    }
} else {
    Write-Host 'SKIP  plugin_python_test (built without CHARONOS_PYTHON)'
    $script:results += [pscustomobject]@{ Test = 'plugin_python_test'; Status = 'skipped' }
}

# The elevated installer's cleanup logic is Pascal Script; check its safety invariants statically.
Write-Host ''
Write-Host 'RUN   inno_security_check'
& (Join-Path $PSScriptRoot '..\tests\inno_security_check.ps1')
if ($LASTEXITCODE -ne 0) {
    Write-Host 'FAIL  inno_security_check'
    $results += [pscustomobject]@{ Test = 'inno_security_check'; Status = 'FAIL' }
} else {
    $results += [pscustomobject]@{ Test = 'inno_security_check'; Status = 'PASS' }
}

$tmp = Join-Path ([IO.Path]::GetTempPath()) ('charonos-pressure-' + [guid]::NewGuid().ToString('N') + '.png')
try {
    Invoke-Test 'pressure_test' (Join-Path $BuildDir 'pressure_test.exe') @($tmp) {
        param($text) Test-Path -LiteralPath $tmp
    }
} finally {
    Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue
}

Invoke-Test 'pressure_test_security' (Join-Path $BuildDir 'pressure_test.exe') @('--security') {
    param($text) $text -match 'pressure_test security: PASS'
}

# MD-1 fixture: an MKV whose Duration element is zero (declared duration unknown) but whose
# stream contains samples. Generated with the bundled ffmpeg and the small Python helper.
$python = Get-Command python -ErrorAction SilentlyContinue
$ffmpegCandidates = @()
if ($env:FFMPEG_ROOT) { $ffmpegCandidates += (Join-Path $env:FFMPEG_ROOT 'bin\ffmpeg.exe') }
$ffmpegCandidates += 'C:\dev\ffmpeg\bin\ffmpeg.exe'
$ffmpeg = $ffmpegCandidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $ffmpeg) {
    $ffmpegCmd = Get-Command ffmpeg -ErrorAction SilentlyContinue
    if ($ffmpegCmd) { $ffmpeg = $ffmpegCmd.Source }
}
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('charonos-md1-' + [guid]::NewGuid().ToString('N') + '.mkv')
if ($python -and $ffmpeg) {
    try {
        & $python.Source (Join-Path $PSScriptRoot '..\tests\fixtures\make_zero_duration_mkv.py') --ffmpeg $ffmpeg --out $fixture | Out-Null
        if ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $fixture)) {
            Invoke-Test 'audio_security' (Join-Path $BuildDir 'audio_test.exe') @('--security', $fixture) {
                param($text) $text -match 'audio security: PASS'
            }
        } else {
            Write-Host 'SKIP  audio_security (fixture generation failed)'
            $script:results += [pscustomobject]@{ Test = 'audio_security'; Status = 'skipped' }
        }
    } finally {
        Remove-Item -LiteralPath $fixture -Force -ErrorAction SilentlyContinue
    }
} else {
    Write-Host 'SKIP  audio_security (python or ffmpeg not found)'
    $script:results += [pscustomobject]@{ Test = 'audio_security'; Status = 'skipped' }
}

# --- media-dependent ------------------------------------------------------
if ($Media) {
    if (-not (Test-Path -LiteralPath $Media)) { throw "Media file not found: $Media" }
    Invoke-Test 'frame_verify' (Join-Path $BuildDir 'frame_verify.exe') @($Media, '50') {
        param($text) $text -match 'FAIL' -eq $false
    }
    Invoke-Test 'audio_test' (Join-Path $BuildDir 'audio_test.exe') @($Media) $null
    Invoke-Test 'playback_probe' (Join-Path $BuildDir 'playback_probe.exe') @($Media, '256') $null
    # track_test takes pixel coordinates (<video> <x> <y> [startFrame]); 320,240 is inside
    # every source size the suite is normally run against.
    Invoke-Test 'track_test' (Join-Path $BuildDir 'track_test.exe') @($Media, '320', '240') $null
} else {
    Write-Host ''
    Write-Host 'SKIP  frame_verify / audio_test / playback_probe / track_test (pass -Media <video>)'
    foreach ($n in @('frame_verify','audio_test','playback_probe','track_test')) {
        $script:results += [pscustomobject]@{ Test = $n; Status = 'skipped' }
    }
}

Write-Host ''
$results | Format-Table -AutoSize
$failed = @($results | Where-Object Status -eq 'FAIL')
if ($failed.Count -gt 0) {
    Write-Host ("{0} test(s) failed." -f $failed.Count)
    exit 1
}
Write-Host 'All executed tests passed.'
exit 0