# CHARONOS Architecture

CHARONOS is a frame-accurate video review and 2D animation tool for animators. It is a native
C++20 / Qt 6 desktop application: no web view, no Electron, no server process and no telemetry.
FFmpeg does the decoding; Qt does the UI and OpenGL rendering.

---

## Module map

```
src/
  app/        edition, version and update-check helpers
  analysis/   silhouette / moving silhouette / edges / value / Notan / motion-highlight filters
  ai/         CHARONOS MCP: the built-in Model Context Protocol server
  export/     frame composition, H.264 / HEVC / ProRes encoders, PNG/JPG/TIFF writers
  media/      frame-source abstraction, FFmpeg decoder, frame cache and server, audio
  model/      project format, sources, annotations, timeline model, annotation clips
  platform/   Win32 helpers (borderless fullscreen, always-on-top, file association)
  track/      KLT point tracker
  ui/         Qt widgets: main window, viewport, timeline, panels, dialogs, icons, styles
tests/        automated console tests
tools/        charonos-mcp.exe (the stdio MCP bridge)
```

| Module | Responsibility |
|---|---|
| `src/model` | Document model: project (`.frvm`), sources, annotations, timeline, annotation clips |
| `src/media` | Decoding, caching, audio playback clock |
| `src/ui` | Viewport, timeline editor, panels, dialogs |
| `src/export` | Encoding and frame composition, layer-aware export |
| `src/analysis` | Image filters (silhouette, edges, Notan, motion highlight) |
| `src/track` | KLT point tracker |
| `src/ai` | CHARONOS MCP protocol server (39 tools) |
| `src/platform` | OS-specific helpers |

---

## Data-flow rules

* **Frames are 0-based** everywhere in the model. Convert to 1-based only when a number is shown
  in the UI.
* **Annotations are stored as a sparse exposure map** (`Source::annotations`), not as one list
  per frame. A key holds until the next key. Use `Source::renderable()`, `Source::editable()`
  and `Source::explicitAt()`; do not iterate the map directly unless you are re-diffing it.
* **Layers belong to the session, not to the source.** New drawings go to the active layer via
  `MainWindow::onAnnotationCreated()`. Exports and thumbnails respect
  `layers::visible / locked / opacity`.
* **Every edit is undoable.** Wrap mutations in `beginEdit()` / `commitEdit()` (or
  `editNoteClips()`), and call `invalidateLayerThumbs()` when layer visibility or opacity changes.
* **The UI and CHARONOS MCP share code.** A capability available to AI assistants is added as a
  `MainWindow` member and wired into `MainWindow::runTool()`; logic is never duplicated in
  `CHARONOS MCP`.

---

## Project format

* The project file is **`.frvm`** (JSON). Earlier `.frvm` and `.json` project files remain
  readable and writable for compatibility.
* A project stores sources, the timeline, trims, drawings, bookmarks, frame notes, tracks and
  settings. Media paths are saved absolute *and* relative to the project.
* Sources can be video files, image sequences or blank animation canvases.

---

## 2D animation

* A **canvas** source of any size and length, with a configurable background colour.
* The **Easy 2D Animation** frame strip shows live thumbnails, per-frame bookmarks and
  drag-to-reorder.
* **Hold** or **Explicit-Only** exposure; explicit keys are stored sparsely so projects stay small.
* **Onion skin** for drawings (by key or by frame distance) and video frames, with tinting, step
  and opacity controls.
* **Motion trail** view for studying spacing across a range.
* Add frame, delete frame, reorder frame, continue-drawing.

---

## Layers (Photoshop-style stack)

* Add, delete, duplicate, reorder, rename, show/hide, lock and per-layer opacity.
* Hidden and locked layers are respected by playback, thumbnails and export.
* New drawings land on the active layer.

---

## Timeline and annotation clips

* Multi-track timeline with video and audio tracks, clip placement, trimming, splitting, moving,
  ripple edits, gaps, per-clip opacity, zoom, position, blend mode, gain and mute.
* **Annotation clips:** drawings presented as blocks on annotation lanes, with move, trim, split,
  duplicate, recolour and delete.

---

## Tracking and analysis

* **KLT point tracker** with forward and backward tracking, track list and per-track state.
* **Motion analysis:** per-frame speed, path length and suggested key poses (stops and direction
  changes) that can be bookmarked directly.
* **Analysis filters:** silhouette, moving silhouette (median background plate), edges, value,
  Notan (2 or 3 levels) and motion highlight (difference from the previous frame).

---

## CHARONOS MCP (AI integration)

* A built-in Model Context Protocol server (39 tools) so AI assistants can inspect frames, draw,
  create 2D animations, edit frames and drive the layer stack.
* The stdio bridge `charonos-mcp.exe` relays to a running CHARONOS's local named pipe, or starts
  `CHARONOS.exe --mcp-stdio` headlessly (offscreen Qt platform) when no GUI is reachable.
* The server is **off by default** and only accepts its own same-user bridge (local named pipe,
  current Windows user only).

---

## Platform

* Borderless fullscreen (F11), saved window geometry, optional always-on-top.
* Per-user registry settings, or portable mode with `portable.ini` next to the executable.
* English and Korean UI, dark theme, user guide, hotkey manager.
* File association for `.frvm`.