# Building CHARONOS

CHARONOS is a native C++20 / Qt 6 application for Windows x64. This guide walks through a clean
build from source and how to produce the unsigned Windows installer.

---

## 1. Prerequisites

| Tool | Version used for the official build | Notes |
|---|---|---|
| Windows | 10 / 11, x64 | Primary target |
| Visual Studio | 2022 | "Desktop development with C++" workload (MSVC v143) |
| CMake | ??3.21 | <https://cmake.org/download/> |
| Ninja | any recent release | <https://ninja-build.org/> |
| Qt | 6.10.3, MSVC 2022 64-bit | Must match the compiler and architecture |
| FFmpeg | shared dev build, `--enable-shared --enable-gpl` | `include/`, `lib/`, `bin/` |
| Inno Setup | 6 | Only needed to build the installer |

### FFmpeg

CHARONOS links `avformat`, `avcodec`, `avutil`, `swscale` and `swresample` directly. You need a
**shared** FFmpeg development build (DLLs + import libraries + headers), for example:

* <https://www.gyan.dev/ffmpeg/builds/> ??`ffmpeg-shared-*-64.zip`
* <https://github.com/BtbN/FFmpeg-Builds/releases> ??`ffmpeg-master-latest-win64-gpl-shared.zip`

Extract it somewhere and remember the path (e.g. `C:\ffmpeg`).

> The build must be a **GPL** build. The official release binaries link GPL-3.0 FFmpeg and are
> therefore covered by the GPL-3.0 as a whole; see `THIRD-PARTY-NOTICES.md`. An LGPL-only FFmpeg
> will link, but the result must not be redistributed as the official release.

---

## 2. Configure and build

Open a PowerShell console, then run the helper script:

```powershell
# Configure and build the Release configuration
.\scripts\build.ps1

# Re-run only the CMake configure step
.\scripts\build.ps1 -Configure

# Also build the console tests in tests\
.\scripts\build.ps1 -Tests
```

`scripts\build.ps1` auto-detects Visual Studio (`vcvars64`), Qt and FFmpeg. Every path can be
overridden:

```powershell
.\scripts\build.ps1 -Qt C:\Qt\6.10.3\msvc2022_64 -FFmpeg C:\ffmpeg -Config Release
```

Or with environment variables:

```powershell
$env:QT_DIR = "C:\Qt\6.10.3\msvc2022_64"
$env:FFMPEG_ROOT = "C:\ffmpeg"
.\scripts\build.ps1
```

The executable is written to `build\CHARONOS.exe`. A post-build step copies the FFmpeg DLLs next
to it.

### Repository configuration (CMake)

| Variable | Default | Purpose |
|---|---|---|
| `FFMPEG_ROOT` | *(required)* | Shared FFmpeg dev build |
| `CHARONOS_REPOSITORY` | `Baek121088/CHARONOS` | GitHub `owner/repo` for the update checker and release links ??set it to your own fork before publishing |
| `CMAKE_BUILD_TYPE` | `Release` | `Release` or `Debug` |
| `BUILD_DEV_TOOLS` | `ON` | Build the console tests in `tests/` |
| `BUILD_FEATURE_TESTS` | `OFF` | Interactive feature regression suite |

Example manual configure:

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
      -DCMAKE_PREFIX_PATH="C:/Qt/6.10.3/msvc2022_64" `
      -DFFMPEG_ROOT="C:/ffmpeg" `
      -DCHARONOS_REPOSITORY="Baek121088/CHARONOS"
cmake --build build --target CHRONOS
```

---

## 3. Run the tests

```powershell
.\scripts\test.ps1
```

`layer_test`, `track_test`, `frame_verify`, `audio_test` and `pressure_test` are quick console
tests and should always pass. `feature_regression` is an interactive suite (off by default).

The tests need to find the Qt DLLs at runtime. If you run them against a raw `build\` directory,
add Qt's `bin` to `PATH` (or run them against the staged installer directory produced by
`scripts\package.ps1`, which already contains the Qt runtime):

```powershell
$env:PATH = "C:\Qt\6.10.3\msvc2022_64\bin;" + $env:PATH
.\scripts\test.ps1
```

---

## 4. Build the installer

Requires [Inno Setup 6](https://jrsoftware.org/isinfo.php):

```powershell
.\scripts\package.ps1
```

This:

1. builds the Release configuration,
2. stages a clean application tree with `windeployqt` (Qt runtime + plugins), the FFmpeg DLLs,
   the Korean Qt translation, documentation and licenses,
3. compiles `installer\CHARONOS.iss`,
4. writes `dist\CHARONOS-Setup-x64.exe` and `dist\SHA256SUMS.txt`.

The installer is **unsigned by design**; Windows SmartScreen will show an unknown-publisher
warning. Verify the download against `dist\SHA256SUMS.txt`.

---

## 5. Repository configuration

The update checker reads GitHub Releases for the repository configured at build time
(`CHARONOS_REPOSITORY`, default `Baek121088/CHARONOS`). If you publish from your own fork, set it:

```powershell
$env:CHARONOS_REPOSITORY = "yourname/yourrepo"
.\scripts\package.ps1
```

---

## 6. Portable use

Copy the installed application folder to a USB drive and add an empty file named
`portable.ini` next to `CHARONOS.exe`. Settings are then stored in a `settings/` folder next to
the executable instead of the registry, leaving the user's own settings alone.