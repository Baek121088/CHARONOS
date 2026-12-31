"""CHARONOS Official Maya Plugin.

Provides the top-level Maya menu: Maya Playblast Receive (127.0.0.1:47285) and the
setup of the Maya-side plug-in (tools/maya), whose CHARONOS > Send to CHARONOS (USD)
exports the scene and opens it in CHARONOS's 3D viewport in one click.
Disabled by default; enable in Edit -> Plugins.
"""

from charonos import app, commands


def _status(_params=None):
    return {
        "plugin": "org.charonos.maya",
        "official": True,
        "playblast_port": 47285,
        "usd_send": True,
    }


def activate():
    app.log("Official Maya plugin activated")
    commands.register("official.maya.status", "Report official Maya plugin status", _status)


def shutdown():
    app.log("Official Maya plugin shutdown")
