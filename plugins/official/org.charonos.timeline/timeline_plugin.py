"""CHARONOS Official Timeline Plugin.

Provides the multi-track Timeline menu and Timeline Editor dock in their native
host positions when enabled in Edit -> Plugins. Disabled by default.
"""

from charonos import app, commands, timeline


def _status(_params=None):
    return {
        "plugin": "org.charonos.timeline",
        "official": True,
        "current_frame": int(timeline.current_frame()),
        "total_frames": int(timeline.total_frames()),
        "fps": float(timeline.fps()),
    }


def activate():
    app.log("Official Timeline plugin activated")
    commands.register("official.timeline.status", "Report official Timeline plugin status", _status)


def shutdown():
    app.log("Official Timeline plugin shutdown")
