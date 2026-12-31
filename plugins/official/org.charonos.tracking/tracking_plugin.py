"""CHARONOS Official Tracking Plugin.

Provides the Tracking menu, Tracking Manager dock, and Tracker tool in their
native host positions when enabled in Edit -> Plugins. Disabled by default.
"""

from charonos import app, commands, media


def _status(_params=None):
    return {
        "plugin": "org.charonos.tracking",
        "official": True,
        "source_count": int(media.source_count()),
        "playhead": int(media.playhead()),
    }


def activate():
    app.log("Official Tracking plugin activated")
    commands.register("official.tracking.status", "Report official Tracking plugin status", _status)


def shutdown():
    app.log("Official Tracking plugin shutdown")
