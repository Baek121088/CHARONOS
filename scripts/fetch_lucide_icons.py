#!/usr/bin/env python3
"""Regenerate src/ui/LucideIcons.inc from lucide-static.

The app embeds Lucide's inner SVG markup so every glyph can be tinted from the palette and
rendered at the exact device pixel ratio. Run this only when the icon set needs to change:

    python scripts/fetch_lucide_icons.py

Requires network access and Python 3 (standard library only). Lucide is ISC licensed:
https://github.com/lucide-icons/lucide/blob/main/LICENSE
"""

from __future__ import annotations

import json
import re
import urllib.request
from pathlib import Path

VERSION = "1.81.0"
BASE = f"https://unpkg.com/lucide-static@{VERSION}/icons/"

# App glyph -> Lucide icon slug. Keep this table in sync with the names used by Icons::icon().
MAPPING = {
    "volume": "volume-2", "mute": "volume-x", "cursor": "square-mouse-pointer", "target": "crosshair",
    "onion": "copy", "pencil": "pencil", "pen": "pen-tool", "highlighter": "highlighter",
    "eraser": "eraser", "lock": "lock", "unlock": "lock-open", "link": "link-2",
    "ripple": "waves", "plus": "plus", "eye-off": "eye-off", "silhouette": "person-standing",
    "image": "image", "layers": "layers", "gap": "between-horizontal-end", "filter": "filter",
    "track-add": "list-plus", "text": "type", "arrow": "move-up-right", "ellipse": "circle",
    "rect": "square", "line": "slash", "move": "move", "width": "stroke-width",
    "undo": "undo-2", "redo": "redo-2", "clear": "x", "trash": "trash-2",
    "start": "skip-back", "end": "skip-forward", "step-back": "chevron-left",
    "step-fwd": "chevron-right", "prev-mark": "arrow-left-to-line",
    "next-mark": "arrow-right-to-line", "play": "play", "pause": "pause", "loop": "repeat-2",
    "sidebar": "panel-left", "toolbar": "panel-left-dashed", "compare": "git-compare",
    "wipe": "square-split-horizontal", "side": "columns-2", "stack": "rows-2", "blend": "blend",
    "swap": "arrow-left-right", "import": "import", "folder": "folder", "film": "film",
    "video": "file-video", "images": "images", "timeline-add": "square-plus", "up": "arrow-up",
    "down": "arrow-down", "sort": "arrow-down-a-z", "export": "upload", "fit": "scan",
    "fullscreen": "maximize", "pin": "pin", "bookmark": "bookmark", "grid": "grid-3x3",
    "eye": "eye", "close": "x", "chevron-down": "chevron-down", "zoom": "search",
    "zoom-in": "zoom-in", "zoom-out": "zoom-out", "settings": "settings", "split": "split",
    "magnet": "magnet", "clock": "clock", "notes": "message-square-text", "graph": "chart-spline",
    "flip": "flip-horizontal", "hud": "scan-eye", "layout": "layout-panel-left",
    "ai": "sparkles", "keyboard": "keyboard", "help": "circle-help", "steps": "list-ordered",
    "cancel": "x", "camera": "camera", "project-2d-animation": "shapes", "project-video": "clapperboard",
    "project-name": "text-cursor-input", "resolution": "monitor", "height": "move-vertical",
    "fps": "gauge", "frames": "gallery-horizontal", "video-length": "timer",
    "background-color": "paint-bucket", "thumbnail": "gallery-thumbnails", "download": "download",
    "download-progress": "download", "duplicate": "copy", "video-info": "info", "create": "plus",
    "check": "check",
    "error": "circle-alert", "refresh": "refresh-cw", "preset-hd": "rectangle-horizontal",
    "preset-1080p": "rectangle-horizontal", "preset-2k": "rectangle-horizontal",
    "preset-4k": "rectangle-horizontal", "preset-square": "square",
    "preset-portrait": "rectangle-vertical", "brush": "brush", "palette": "palette",
    "monitor": "monitor", "aspect-landscape": "rectangle-horizontal", "aspect-square": "square",
    "aspect-portrait": "rectangle-vertical",
    # Item #31: Frame Notes markdown toolbar
    "md-bold": "bold",
    "md-italic": "italic",
    "md-underline": "underline",
    "md-strike": "strikethrough",
    "md-heading": "heading",
    "md-bullets": "list",
    "md-numbers": "list-ordered",
    "md-checklist": "list-todo",
    "md-quote": "text-quote",
    "md-code": "code",
    "md-divider": "minus",
    # Item #36: text colour and highlight (highlight reuses "highlighter")
    "md-color": "baseline",
    "note-edit": "square-pen",
    "more": "ellipsis",
}

OUT = Path(__file__).resolve().parents[1] / "src" / "ui" / "LucideIcons.inc"


def fetch(slug: str) -> str:
    with urllib.request.urlopen(BASE + slug + ".svg", timeout=30) as response:
        svg = response.read().decode("utf-8")
    match = re.search(r"<svg[^>]*>(.*)</svg>", svg, re.S)
    if not match:
        raise RuntimeError(f"unexpected SVG for {slug}")
    inner = re.sub(r"<!--.*?-->", "", match.group(1), flags=re.S)
    return " ".join(inner.split())


# Item #36: stroke weights that differ from the Lucide default (the Bold button reads bold).
STROKE_OVERRIDES = {"md-bold": "3.2"}


def main() -> None:
    icons = {name: fetch(slug) for name, slug in MAPPING.items()}
    for name, width in STROKE_OVERRIDES.items():
        icons[name] = icons[name].replace("<path ", f'<path stroke-width="{width}" ')
    lines = [
        "// Lucide icons (https://lucide.dev), lucide-static " + VERSION + ", ISC License.",
        "// Generated by scripts/fetch_lucide_icons.py. Do not edit by hand.",
        "{",
    ]
    for name, body in sorted(icons.items()):
        if ')"' in body:
            raise RuntimeError(f"raw-string delimiter in {name}")
        lines.append(f'    {{ QStringLiteral("{name}"), R"({body})" }},')
    lines.append("}")
    OUT.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Wrote {len(icons)} icons to {OUT}")


if __name__ == "__main__":
    main()
