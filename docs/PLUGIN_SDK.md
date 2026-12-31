# CHARONOS Plugin SDK — API v1

CHARONOS 1.2.7 embeds Python 3.14 through pybind11. Plugins are **trusted, in-process**
Python packages. The host owns every Qt widget; a plugin receives a `HostContext` and
populates host-created widgets through the `charonos.ui` API. There is no raw
`MainWindow`, `FrameServer`, `FrameCache` or FFmpeg access.

> **Not a sandbox.** Embedded Python runs in the CHARONOS process. A plugin can crash or
> hang the app. A future worker-process runtime can replace `PluginRuntime` without
> changing the API.

## 1. Layout

```
sdk/
  charonos/__init__.py          # public package; re-exports the embedded _charonos module
  examples/VideoAnalyzer/
    manifest.json
    videoanalyzer.py
```

The host adds the installed plugin directory and `sdk/` to `sys.path` before importing the
plugin's `entry_point`.

## 2. Manifest

`manifest.json` at the archive root:

```json
{
  "id": "org.charonos.videoanalyzer",
  "name": "Video Analyzer",
  "version": "1.0.0",
  "api_version": 1,
  "host_min_version": "1.2.7",
  "entry_point": "videoanalyzer:activate",
}
```

Rules:

- `id`: `[a-z0-9][a-z0-9.-]{1,63}`; unique across installed plugins.
- `version`: `MAJOR.MINOR.PATCH` (numeric, no leading zeros).
- `api_version`: must be `1`.
- `host_min_version`: semver `<= 1.2.7`.
- `entry_point`: `module:attribute`; the module is imported and the attribute is called
  with no arguments during load.
- `permissions`: optional, informational only. Any strings are accepted; no permission is enforced.

Before installing an external package, the Plugin Manager shows a trust warning. Plugins are
trusted code; install only packages from sources you trust.
- Unknown manifest fields are ignored (additive minor compatibility).

## 3. `.zip` packages

Standard `.zip` is the official plugin format; `.chplugin` remains accepted as an alias.
The archive has `manifest.json` at the root. The installer:

- rejects absolute paths, drive letters, `..`, duplicate names and symlink entries;
- caps entries, per-file size and total size;
- stages into a temporary directory, validates the staged manifest, then swaps;
- keeps the previous version until the new one validates;
- removes only the plugin-owned directory on uninstall.

Install from CHARONOS's plugin manager (Phase 3) or programmatically through
`PluginHost::installArchive`.

## 4. Python API

```python
import charonos
from charonos import app, commands, events, media, project, settings, tasks, timeline, ui
```

### `charonos.app`

- `version()` -> host version string (`"1.2.7"`).
- `api_version()` -> `1`.
- `plugin_id()`, `plugin_name()`, `plugin_version()`, `plugin_dir()`.
- `log(message)` -> per-plugin log file.

### `charonos.media`

- `open_source(path)` -> ask the host to import media (trusted plugin only).
- `source_count()` -> number of loaded sources.
- `current_clip()` -> `SourceMeta` (width, height, fps, frame_count, duration, codec,
  pixel_format, decoder, variable_frame_rate, has_audio, start_time, file_name, id).
- `source(id)` -> `SourceMeta`; raises `KeyError` if unknown.
- `sources()` -> list of `SourceMeta`.
- `playhead()` -> current timeline frame.
- `duration()`, `fps()`, `resolution()` -> current clip values.

### `charonos.timeline`

`current_frame()`, `total_frames()`, `fps()`, `playing()`; `seek(frame)`, `play()`, `pause()`, `stop()`.

### `charonos.project`

`name()`, `session()`, `source_count()`; `open(path)`, `save(path)` (host-mediated).

### `charonos.annotation`

`list()`, `add(**fields)` (host-mediated annotation edits).

### `charonos.export`

`export_frame(path)`, `export_video(path)` (host-mediated, trusted plugin only).

### `charonos.commands`

- `register(name, description, callback)`; callback receives a `dict` and returns a
  JSON-serializable value.
- `execute(name, params)` -> result; errors are returned as `{"error": ...}`.
- `has(name)` -> bool.

### `charonos.events`

- `connect(name, callback)` for `startup`, `shutdown`, `media_opened`, `media_closed`,
  `playback_started`, `playback_stopped`, `project_opened`, `project_saved`, `media_changed`,
  `annotation_added`, `annotation_removed`, `setting_changed`.
- P1 emits `startup` and `shutdown`; the remaining events are reserved for later phases.

### `charonos.tasks`

- `run(name, function)` -> task id; the function runs on a worker thread with the GIL.
- `cancel(id)`; cooperative: the function must poll `cancel` if it needs to abort.
- `progress(id, value, message)` -> host log.
- Tasks must not touch Qt widgets or call Maya/host APIs that require the main thread.

### `charonos.settings`

- `get(key, default)`, `set(key, value)`, `remove(key)`.
- Group is always `plugins/<id>`; a plugin cannot read another plugin's settings.

### `charonos.ui` (host-owned)

- `add_menu_item(path, label, callback)` -> action id.
- `add_toolbar_action(label, callback)` -> action id.
- `add_dock(title)` -> host-created `QWidget` address (use `add_label`/`add_button`).
- `add_label(parent, text)`, `add_button(parent, text, callback)`.
- `show_message(text)`.

The host creates and owns the `QMenu`, `QAction`, `QDockWidget` and `QWidget`; the plugin
only populates the returned widget. In headless tests `add_dock` returns `0`.

## 5. Example

`VideoAnalyzer` registers `videoanalyzer.analyze`, adds a host-owned menu item, reads
`charonos.media` metadata and logs through `charonos.app.log`. Its `activate()` is the
manifest `entry_point`; `shutdown()` is called on unload.

## 6. Build and install

- CMake option `CHARONOS_PYTHON=ON` (default) with `Python3_EXECUTABLE` and
  `pybind11_DIR` (or `python -m pybind11 --cmakedir`).
- If Python3/pybind11 are missing, the build falls back to the lifecycle-only null
  runtime; plugins can be discovered/enabled but not executed.
- `scripts/package.ps1` stages `sdk/` next to `CHARONOS.exe`.
- The Python runtime itself is **not bundled yet**; the app requires Python 3.14 on the
  target machine (or a future embeddable runtime staged by the installer). This is a
  known Phase-2 packaging limitation.

## 7. Compatibility

- `api_version` 1; host 1.2.7.
- Additive fields/methods are allowed within minor versions; a different major is
  rejected.
- Unknown manifest fields are ignored; arbitrary permission strings are accepted (informational only).
- P1 does not persist plugin data in `.frvm` v8.

## 8. Debug

- Per-plugin log: `<plugin data>/logs/<id>.log`.
- Enable `PYTHONVERBOSE=1` / `PYTHONFAULTHANDLER=1` for import diagnostics.
- `plugin_python_test` loads `VideoAnalyzer` through the real `PythonPluginRuntime` and
  asserts command registration plus real media metadata.