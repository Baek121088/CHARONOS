# Third-Party Notices

CHARONOS's own source code is licensed under the MIT License (see `LICENSE`).
It is built on top of the following third-party components. Their licenses apply
to their respective code, and the notices below must be kept with any
redistribution of the binaries.

---

## 1. Qt 6.10.3 ??LGPL-3.0

| | |
|---|---|
| Project | The Qt Company ??<https://www.qt.io/> |
| Version used | 6.10.3 (MSVC 2022 64-bit) |
| License | GNU Lesser General Public License, version 3 |
| Text | `licenses/LGPL-3.0.txt` (with `licenses/GPL-3.0.txt`) |

CHARONOS links Qt dynamically. `windeployqt` copies the required Qt DLLs
(Qt6Core, Qt6Gui, Qt6Widgets, Qt6Network, Qt6OpenGL, Qt6OpenGLWidgets, Qt6Svg)
and the platform, style, image-format, icon-engine and TLS plugin directories
next to `CHARONOS.exe`. The TIFF, WebP and TGA image-format plugins come from the
Qt Image Formats add-on (LGPL-3.0); they contain libtiff (libtiff license) and
libwebp (BSD-3-Clause), whose notices are part of Qt's third-party attributions.

LGPL-3.0 compliance notes for redistributors:

* Qt is **not** statically linked into `CHARONOS.exe`; the Qt DLLs are shipped
  as separate, replaceable files in the installation directory. A user can swap
  them for another compatible Qt 6.10.x build.
* The Qt source used to build the official binaries is available from
  <https://download.qt.io/archive/qt/6.10/6.10.3/single/>.
* CHARONOS does not modify Qt.

## 2. FFmpeg 8.1 ??GPL-3.0

| | |
|---|---|
| Project | FFmpeg ??<https://ffmpeg.org/> |
| Version used | n8.1.3 (shared build, `--enable-gpl --enable-version3`) |
| License | GNU General Public License, version 3 |
| Text | `licenses/GPL-3.0.txt`, `licenses/FFmpeg-GPL-3.0.txt` |

CHARONOS links `avformat`, `avcodec`, `avutil`, `swscale` and `swresample`
dynamically and ships the corresponding FFmpeg DLLs.

The FFmpeg build used for the official binaries enables GPL components
(`--enable-gpl --enable-version3`), which include, among others, the following
separately licensed libraries:

| Library | License |
|---|---|
| x264 | GPL-2.0-or-later |
| x265 | GPL-2.0-or-later |
| libvpx | BSD-3-Clause |
| libvorbis / libopus | BSD-3-Clause |
| libmp3lame | LGPL-2.1-or-later |
| libass | ISC |
| libfreetype / libharfbuzz / libfribidi | GPL-2.0-or-later / MIT / LGPL-2.1-or-later |
| dav1d, rav1e, SVT-AV1, libaom, libjxl | BSD-2-Clause / MIT / BSD-3-Clause / ISC |
| libplacebo | LGPL-2.1-or-later |
| oneVPL / AMF / NVDEC | MIT |
| libdvdread / libdvdnav | GPL-2.0-or-later |

### AV1 encoders used by the export UI

The bundled FFmpeg build also provides the AV1 encoders exposed by the Export window:

| Encoder | License | Notes |
|---|---|---|
| SVT-AV1 (`libsvtav1`) | BSD-3-Clause | Software fallback; works without a supported GPU |
| libaom (`libaom-av1`) | BSD-3-Clause plus the AOM patent license | Alternative software encoder |
| NVENC (`av1_nvenc`) | MIT (NVIDIA headers) | Requires an Ada-generation NVIDIA GPU or newer |
| QSV (`av1_qsv`) | MIT (Intel oneVPL headers) | Requires an Intel Arc/Xe2-class GPU |
| AMF (`av1_amf`) | MIT (AMD AMF headers) | Requires an RDNA3-class AMD GPU |

These encoders are part of the FFmpeg shared libraries already listed above; CHARONOS
does not ship separate AV1 binaries. When the selected encoder is unavailable, the
Export window falls back to another AV1 encoder, then HEVC, then H.264.

Because the binaries link GPL-3.0 code, **the distributed Windows binaries are
covered by the GPL-3.0 as a whole**. CHARONOS's own source code is separately
available under the MIT License.

GPL-3.0 corresponding source: the exact FFmpeg configuration used for a build is
printed by `ffmpeg.exe -version`. The matching FFmpeg source is available at
<https://ffmpeg.org/download.html> and the sources of the libraries listed
above at their respective project sites. Written offers for the corresponding
source are valid for three years from the date of distribution.

## 3. yt-dlp (optional, not bundled)

| | |
|---|---|
| Project | yt-dlp ??<https://github.com/yt-dlp/yt-dlp> |
| License | Unlicense (public domain) |

CHARONOS does **not** bundle yt-dlp. The optional *Video Download* feature
searches for an `yt-dlp.exe` already installed on the machine and never
downloads, installs or updates it.

## 3a. Python 3.14 (bundled runtime for plugins)

| | |
|---|---|
| Project | CPython - <https://www.python.org/> |
| License | Python Software Foundation License (PSF-2.0); see `licenses/Python-LICENSE.txt` |

Installers ship the Python runtime that CHARONOS embeds for Python plugins:
`python314.dll` next to `CHARONOS.exe` and the `python` folder (precompiled
standard library and extension modules, including OpenSSL, libffi, SQLite,
zlib, bzip2, liblzma, zstd and expat, each under the license listed in
`licenses/Python-LICENSE.txt`). Users do not need to install Python.

## 3b. Microsoft Visual C++ runtime (bundled)

| | |
|---|---|
| Project | Microsoft Visual C++ 2015-2022 Redistributable (x64) |
| License | Microsoft Visual Studio redistributable code (see the Visual Studio license terms) |

Installers ship the redistributable runtime DLLs (`vcruntime140.dll`, `vcruntime140_1.dll`,
`msvcp140*.dll`, `concrt140.dll`) next to `CHARONOS.exe` (app-local deployment), so CHARONOS
starts on PCs without the Visual C++ Redistributable installed.

## 4. Build-time tools (not redistributed)

| Tool | License | Used for |
|---|---|---|
| CMake ??3.21 | BSD-3-Clause | Build system |
| Ninja | Apache-2.0 | Build backend |
| Inno Setup 6 | Inno Setup License | Windows installer |

## 5. CHARONOS

| | |
|---|---|
| Project | CHARONOS ??<https://github.com/Baek121088/CHARONOS> |
| Version | 0.0.1 |
| License | MIT (see `LICENSE`) |

CHARONOS was developed as a clean-room project. It reads and writes a
documented JSON project format (`.frvm`) and can still open the older
`.frvm` / `.json` project files for compatibility.