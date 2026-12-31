# Changelog

All notable changes to CHARONOS are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project
uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.2.9] - 2026-12-04

### Added
- **Clip adjustments (fx), stage 1.** Timeline video clips get a stack of non-destructive
  adjustments, like layer styles: Brightness / Contrast, Exposure, Saturation and Opacity. Each
  one has its own on/off switch, an Amount (0-100) and its values; they apply top to bottom
  (move up / down, reset, remove), and "Bypass all" shows the original without losing them.
  Edit them in Clip Properties ("+ fx"); the viewer previews while the dialog is open, OK is one
  undo step and Cancel restores the clip. The viewer (GPU shader) and export (CPU) use the same
  maths, onion-skin frames of the clip follow it, and the stack is saved in the clip as
  `"adjust": { "bypass", "stack": [...] }` (kinds by name; kinds from a newer version are kept).
  A source viewed on its own (solo / compare) is shown without its clips' adjustments.
- **Clip adjustments (fx), stage 2.** Video clips with adjustments show an "fx" chip in the timeline
  (dim while bypassed or all switched off). The clip's right-click menu has Adjustments (fx): Edit,
  Add (to every selected video clip), Bypass (show original), Copy / Paste Adjustments (paste goes
  to the whole selection) and Remove; each is one undo step. MCP `timeline` lists a clip's
  `adjust` and `set` accepts `adjust` (the same object as in the project file; unknown kinds are
  refused, `{}` removes them) and `adjust_bypass`.
- **Clip adjustments (fx), stage 3.** Six more kinds: Levels (input / output black and white),
  Gamma, Hue, Color Balance (RGB gain), Grayscale and Invert (10 in all, same maths in the viewer
  and in export). The Amount of each adjustment can be keyframed (diamond button): keys sit on
  source frames, so they stay with the picture when the clip is trimmed or moved, and the amount
  runs linearly between them. Presets save a whole stack by name (in the user settings, for every
  project) and apply it from the editor or the clip menu (Adjustments (fx) > Apply Preset). New
  Window > Adjustments (fx) dock edits the selected video clip, or the one under the playhead,
  without a dialog: changes show at once and become one undo step after a short pause. The dock
  uses a compact layout (each slider on its own full-width line), so it fits a narrow side column.
- **Clip adjustments (fx), stage 4.** fx has its own menu in the menu bar, right of Video: the
  Adjustments panel, Clip Adjustments (the selected clips, or the one under the playhead) and Source
  Adjustments. A source can now have its own stack: it applies to every clip of that source (before
  each clip's own), to the source viewed alone and to B when comparing, is saved with the project,
  and every change is one undo step (fx menu, the source's right-click menu > Source Adjustments,
  the Adjustments panel's Clip / Source switch, or the MCP tool `set_source_adjust`). Three layer
  styles draw around a picture, behind it, like Photoshop's: Drop Shadow (distance, light angle,
  size, spread, colour), Outer Glow (size, spread, colour) and Stroke (size, colour); their Opacity
  can be keyframed like any amount. They follow the clip's rectangle (scaled or moved clips, e.g.
  Picture in Picture) and the viewer and export draw them the same way, only inside the frame.
- **Shape editor.** Drawing a rectangle, ellipse, line or arrow (or double-clicking one) opens a
  compact two-row editor like the text editor: line thickness, line colour, opacity, fill on/off,
  fill colour and opacity, and corner radius. Enter applies, Esc cancels. New shapes start with
  the last fill and corner radius.
- **Corner rounding handle.** Rectangles and texts with a background show a round handle inside
  the top-left corner of the selection outline; dragging it sets the corner radius.
- **Compare with one video.** Compare mode opens with a single video (or none); the empty pane
  shows a "+" that picks a project video or opens a new one.
- **4-Up Grid compare (Shift+5).** A, B, C and D in a 2 x 2 grid. Hovering a corner of the viewer,
  or the right / bottom edge of the layout, shows a "+" cursor; clicking it adds one more compare
  window (switches to the grid). Empty panes show a "+" to add a video.
- **Maya to CHARONOS in one click (USD).** The Maya plug-in (`tools/maya/charonos_maya_plugin.py`,
  Plug-in Manager > Browse, or Maya > Copy Maya Plug-in Setup Script in CHARONOS) adds a CHARONOS
  menu to Maya: "Send to CHARONOS (USD)" exports the selection (or the whole scene when nothing is
  selected) with Maya's USD exporter and opens it in CHARONOS's 3D viewport. A CHARONOS that is
  already running takes the file (`CHARONOS.exe --open-3d <file>`, a pipe only this Windows user can
  reach) and comes to the front; otherwise one starts. The 3D Viewport plugin is turned on when it
  is off. The export folder (Documents/CHARONOS/Maya Exports/<scene>_<time>) is self-contained:
  textures are copied next to the file, and formats CHARONOS cannot read (TGA, TIFF, EXR...) are
  converted to PNG. The menu also has Send Selection Only / Send Whole Scene, Add Shelf Button,
  Set CHARONOS Location... and Open Export Folder. Installers ship the `tools/maya` folder.
- **USD scenes in the 3D viewport.** A new USD (text) reader replaces the pattern matching one
  (kept as a fallback): the prim hierarchy with every transform op (pivots, inverted ops, all
  rotate orders, orient, matrix, reset), each mesh with its own UsdPreviewSurface material and
  texture (also per-face material subsets, display colour, linear colours shown as in Maya),
  faceVarying / vertex UVs and normals (hard edges stay hard, UV seams stay smooth), animated
  transforms, point animation (blend shapes, deformers, caches) and UsdSkel skinning (joints, bind
  and rest transforms, skin weights, joint animation). Animation plays on the timeline at the
  file's frame rate and range. Checked against Maya 2025: every mesh's bounds and every joint's
  position at frames 1, 12 and 24 match Maya's own values (`tests/maya_usd_scene.py`,
  `tests/fixtures/maya_usd`).
- **Bone pose and controllers.** Models with a skeleton get a Pose button in the 3D viewport. In
  pose mode the bones, joints and Maya's NURBS controllers (exported with the joint each one
  drives, in their Maya colours) are drawn over the model; dragging a joint, bone or controller
  rotates that joint about the view axis, Shift+drag twists it along the bone, and the side panel
  sets the selected joint's X / Y / Z rotation, resets one joint or all, and has its own undo /
  redo (also Ctrl+Z / Ctrl+Y in the viewport). The pose sits on top of the animation and is not
  saved with the project.

### Changed
- **Resize handles follow the usual convention.** The opposite corner or side stays put; corner
  handles resize width and height together (Shift or Ctrl: freely; Alt: from the centre); side
  handles move only their own side.
- **Frame notes dock lists saved notes only.** Its header has compact New / Edit / Full screen /
  Export buttons; notes are written and edited in the note window.
- **Text colour is remembered.** The colour chosen in the text editor (and the shape editor's line
  colour and thickness) becomes the brush, so the next text or shape starts with it.
- **Colour dialog.** OK and Cancel are larger (at least 112 x 38 px).
- **Split Clips at Playhead in the timeline's right-click menus.** The Ctrl+B command (Edit > Split
  Clips at Playhead) is also offered when right-clicking the scrub bar and an empty part of the
  timeline editor; it is the same command, so a custom shortcut shows there too.
- **Video > Onion Skin shows a check mark while it is on.** The menu item stays in step with the
  toolbar button, Shift+O, the viewer's right-click menu, Settings and MCP `set_onion`.

### Removed
- **Maya Sync / Live Sync and Maya viewport streaming.** The live link (ports 47286 / 47287: Maya's
  viewport image in CHARONOS, two-way camera / timeline sync, Maya tools and hotkeys from
  CHARONOS, Maya session and cameras in the project panel) and the Experimental settings page that
  switched it on are gone; Maya scenes now come over as USD (above). Playblast Receive (47285) is
  unchanged. The removed sources are kept outside the build in `Archive/1.2.9-maya-live-sync`.

### Fixed
- **Onion skin showed only video frames, not the drawn notes (since 1.2.8 and earlier).** With
  drawing mode on (Edit > Settings > Advanced > Drawing mode, one-frame exposure) the drawings on
  the neighbouring frames were skipped entirely, and while comparing the ghosts were taken from
  source A instead of the compare canvas the notes are drawn on. Both now ghost the previous and
  next drawings (Keys and Frames modes, before / after colours); in drawing mode only frames drawn
  on exactly count. Ghosts also follow layer opacity and hidden annotation lanes.
- **The window could not be made narrow for a portrait (1:1, 3:4) clip, in view mode too.** The
  hidden 3D viewport page (wide toolbar) set the window's minimum width even while not
  shown (about 1390 px), and the transport bar never gave way. Only the shown viewer page counts
  now, and the transport bar drops its extras as the window narrows (volume, playback resolution,
  keep on top, timecode, bookmark jumps, zoom, mute, loop, toolbar, compare, in that order; play,
  step, first / last, view mode and full screen always stay). View mode can now go down to 320 px,
  the normal layout to the width of its panels. Status messages wrap in a narrow viewer.
- **Easy 2D Animation previews were always 16:9.** On a 4:3, 1:1, portrait or other canvas the
  frame strip (and its right-hand list) painted every preview as a 16:9 slide, the canvas letterboxed
  inside it. Each preview now has the canvas's own shape, centred in the same box, with a thin edge;
  the "+" tile matches it. The cells keep their size, so the strip's height, scrolling and frame
  order are unchanged. Layer thumbnails in the Layers panel follow the canvas shape the same way.
- **In / Out points were not undoable.** Set In / Set Out (I / O), Clear In/Out, Loop In/Out,
  Mark Clip (X), Loop This Review Range and the MCP `set_in_out` tool are now each one undo step
  (timeline, or the source viewed on its own). Undoing a clip edit still leaves In / Out alone.
- **CHARONOS no longer needs Python installed.** Since 1.2.7 the app embeds Python for plugins,
  but installers did not ship it, so CHARONOS did not start on PCs without Python 3.14. Installers
  now include the Python runtime (`python314.dll` and a `python` folder with the standard library),
  and plugins run on it in isolated mode, so an installed Python (or `PYTHONHOME` / `PYTHONPATH`)
  no longer affects them.
- **CHARONOS no longer needs the Visual C++ Redistributable.** Installers never shipped the
  Microsoft C++ runtime, so CHARONOS could fail to start on a fresh Windows. The runtime DLLs
  (`vcruntime140*.dll`, `msvcp140*.dll`, `concrt140.dll`) are now installed next to
  `CHARONOS.exe`, and `scripts/package.ps1` stops if it cannot find them.
- **TIFF export and TIF / WebP / TGA import did not work.** The Qt kit used for the installers
  had no TIFF, WebP or TGA plugin, so TIFF image sequences and stills failed with "Unsupported
  image format" and those files could not be imported. Installers now ship the Qt Image Formats
  plugins (`imageformats/qtiff.dll`, `qwebp.dll`, `qtga.dll`); `scripts/package.ps1` takes them from
  the Qt kit or the add-on and stops if they are missing. TGA files need the usual TGA 2.0 footer
  (what Photoshop and most tools write).
- **Line breaks in frame notes.** Every Enter is kept as a line break when the note is saved and
  shown.
- **Shape line thickness when stretched.** Stretching a rectangle or ellipse vertically or
  horizontally no longer makes some sides or corners thinner.
- **Delete** removes the selected source in the project panel and the selected note card in the
  notes dock.

## [1.2.6] - 2026-11-27

### Added
- **Compare "Both" audio.** The compare-mode Sound selector now offers a **Both** option
  that plays clip A and clip B audio together, with clip A kept as the master clock and
  -3 dB headroom applied to each source.
- **Codec auto-select with Settings override.** Playback and export now auto-select the
  codec (H.264 / HEVC / AV1) from the source, and the Settings dialog lets you override
  the codec explicitly when needed.

### Fixed
- **D-001 — Both playhead no longer freezes.** When clip B is longer than clip A, the Both
  playhead now reaches the Out point and loops instead of freezing on A's last frame while
  B's audio keeps playing.
- **D-002 — compareBothMix rebuilt only on restart.** The Both mix is no longer rebuilt on
  every audio tick; it is built once on restart.
- **D-003 — scrub in Both plays A+B.** Scrubbing (Alt-drag) in Both mode now plays A and B
  audio together.

### Security
- **Project load caps.** Project loading enforces size/complexity limits so a malformed or
  oversized project cannot exhaust memory or CPU.
- **Path containment.** File access is confined to the expected project/download roots;
  paths that escape those roots are rejected.
- **Thumbnail SSRF.** Thumbnail generation validates URLs and refuses unsafe schemes and
  untrusted hosts, preventing server-side request forgery.
- **Audio decode budget.** Audio decoding is bounded by a work budget so a hostile or
  oversized file cannot stall the application.

### Phase-3 robustness
- **Sequence-export overwrite guard.** Exporting an image sequence no longer silently
  overwrites existing frames; it warns and requires confirmation.
- **Both export.** Export with Sound = Both now renders the combined A+B audio instead of
  A-only.
- **Frame-stall placeholder.** A stalled or undecodable frame now shows a placeholder
  instead of freezing the viewer.
- **Locked-track paste.** Pasting onto a locked track is rejected instead of corrupting the
  track.
- **Fade clamp.** Fade and gain values are clamped to valid ranges.
- **Project validation.** Projects are validated on load; malformed data is reported rather
  than applied.
- **FrameServer race.** Fixed a race in the frame server that could drop or duplicate
  frames under concurrent access.

## [1.2.5] - 2026-11-26

### Changed
- Rebranded from MiruPlayer back to **CHARONOS**. The application name, window title,
  executable (`CHARONOS.exe`), installer and in-app text now read CHARONOS, and the
  window/app icon is the CHARONOS icon.
- Update checks and release links now point at the `Baek121088/CHARONOS` repository, so
  `Help > Check for Updates` downloads and installs releases published there.

### Notes
- This release carries the complete 0.0.4 feature set and fixes under the CHARONOS name
  and version 1.2.5. The project file format (`.frvm`) is unchanged.

## [0.0.4] - 2026-11-26

### Fixed
- **Android crash after a while (delayed).** The viewer leaked a set of OpenGL
  textures every time the project was replaced (notably New Project → 2D
  animation, which rebuilds layers): `Viewport::clearFrame()` dropped the layer
  textures without deleting them. On Android's limited GPU memory this built up
  until the GL context was lost and the app closed. The textures are now released
  on clear, and texture/FBO ids are reset on context loss (background/resume) so
  they are recreated instead of bound stale.
- **Update download is verified.** `Help > Check for Updates` now downloads the
  release's `SHA256SUMS.txt` and verifies the SHA-256 of the installer before
  launching it; a mismatch cancels the update and opens the release page.

### Security
- Android signing keys (`keystore/`, `*.jks`) are git-ignored and never committed.

## [0.0.3] - 2026-11-26

### Fixed
- **Stale panels after creating or opening a project.** Creating a new project (especially a
  2D animation) no longer leaves the previous project's Layers, Animation, Properties, Notes,
  Motion Graph, Marks or Timeline Editor panels on screen. The whole UI is rebuilt from the new
  project every time one is created or loaded, so no panel keeps the old project's rows.
- **New Project dialog layout.** The dialog is now a fixed size that fits its content: it can no
  longer be resized larger, and the empty gap that appeared when dragging it bigger is gone.

## [0.0.2] - 2026-11-22

### Added

**Analysis grids**
- Grid menu (top menu bar, right of Video) with eight independent, simultaneously usable
  overlays: rule of thirds, center crosshair, uniform grid, diagonal grid, golden ratio
  (divisions + spiral), safe area (action + title safe), perspective guides (one/two/three
  point) and an adjustable horizon line.
- Grid Settings (Settings menu): global opacity (0–100%), grid colour (hex field + picker) and
  line thickness, applied live to every active overlay.
- Grid state and appearance persist across restarts; overlays render over the video picture only
  and stay aligned at any zoom, letterboxing or window size.

### Changed
- Simple status messages (e.g. "CHARONOS MCP server on") now appear centered over the viewer.
- Update checks and release links point at the `Baek121088/CHARONOS` repository; fixed the
  release-asset download URL validation.
- Updates install with one button: the update dialog downloads the installer over HTTPS
  (with progress and cancel) and launches it directly — no need to visit the release page.
  The release page remains available as a fallback.

## [0.0.1] - 2026-11-21

First public release of CHARONOS as an independent, MIT-licensed, clean-room C++/Qt
application. It builds on the work done in earlier internal builds of this project and keeps
their project format readable.

### Added

**Review and playback**
- Frame-exact decoding of video files and image sequences (FFmpeg `avformat`/`avcodec`,
  `swscale`, `swresample`) with a shared frame cache and background prefetch.
- Playback controls: play/pause, frame stepping, in/out loop range, endless scrubbing,
  frame counter overlay, colour-channel isolation (RGB / R / G / B), mirror and grid.
- A/B comparison against any other source: wipe, side-by-side, top/bottom and blend layouts,
  with independent annotations on each side and a choice of audio source.
- Project View with sessions: keep several review/animation sessions in one document.

**Drawing and layers**
- Drawing tools: freehand (pen, pencil, highlighter), line, arrow, rectangle, circle, text,
  image insert, object eraser and pixel-level eraser.
- Pressure-sensitive strokes, stroke width and opacity, and a 2D transform (move, rotate,
  stretch) for existing objects.
- Photoshop-style layer stack: add, delete, duplicate, reorder, rename, show/hide, lock and
  per-layer opacity. Hidden and locked layers are respected by playback, thumbnails and export.
- New drawings land on the active layer.

**2D animation**
- Canvas source of any size and length, with a configurable background colour.
- Easy 2D Animation frame strip with live thumbnails, per-frame bookmarks and drag-to-reorder.
- Hold or Explicit-Only exposure; explicit keys are stored sparsely so the project stays small.
- Onion skin for both drawings (by key or by frame) and video frames, with tinting, step and
  opacity controls.
- Motion trail view for studying spacing across a range.
- Add frame, delete frame, reorder frame, and continue-drawing behaviour.

**Timeline and annotation clips**
- Multi-track timeline with video and audio tracks, clip placement, trimming, splitting,
  moving, ripple edits, gaps and per-clip opacity, zoom, position, blend mode, gain and mute.
- Annotation clips: drawings presented as blocks on annotation lanes, with move, trim, split,
  duplicate, recolour and delete.
- Motion graph editor for animating clip and annotation properties over time.

**Tracking and analysis**
- KLT point tracker with forward and backward tracking, track list and per-track state.
- Motion analysis: per-frame speed, path length and suggested key poses (stops and direction
  changes) that can be bookmarked directly.
- Analysis filters: silhouette, moving silhouette (median background plate), edges, value,
  Notan (2 or 3 levels) and motion highlight (difference from the previous frame).

**Export**
- Video export to MP4 (H.264, NVENC H.264, HEVC NVENC) and MOV ProRes.
- Image sequences to PNG, JPEG and TIFF, with configurable range, scale and padding.
- Single-frame export with annotations, tracks and a caption, in layer-aware form.
- Exports include annotations outside the picture area when requested, with an automatic
  margin that contains every overflowing annotation.

**AI integration (CHARONOS MCP)**
- Built-in Model Context Protocol server (39 tools) so AI assistants can inspect frames,
  draw, create 2D animations, edit frames and drive the layer stack.
- stdio bridge (`charonos-mcp.exe`) that any MCP client can start; the server is off by default
  and only accepts its own same-user bridge.
- Optional video download through an existing `yt-dlp.exe` on `PATH` (never bundled, never
  downloaded or updated by CHARONOS).

**Platform and application**
- Borderless fullscreen (F11) with saved window geometry and optional always-on-top.
- Per-user settings in the registry, or portable mode with `portable.ini` next to the
  executable.
- English and Korean UI, dark theme, user guide, and a hotkey manager.
- File association for `.frvm` (and read support for older `.frvm` / `.json` projects).
- Windows x64 installer (Inno Setup), unsigned by design.

### Notes

- The project file format is `.frvm` (JSON). Earlier `.frvm` and `.json` projects remain
  readable and writable.
- The distributed binaries link GPL-3.0 FFmpeg and LGPL-3.0 Qt; CHARONOS's own source is
  MIT. See `THIRD-PARTY-NOTICES.md`.

### Heritage

Earlier internal builds of this project were published under the CHARONOS name and version
1.2.x. Those builds are no longer maintained; this entry documents the feature set of the
0.0.1 line only.

[0.0.2]: https://github.com/Baek121088/CHARONOS/releases/tag/v0.0.2
[0.0.1]: https://github.com/Baek121088/CHARONOS/releases/tag/v0.0.1