"""CHARONOS Official 3D Viewport Plugin.

Provides the native Maya-style 3D Viewport (FBX, OBJ, USD/USDA/USDZ, Alembic .abc, STL)
and enables the '3D Animation' project type directly beneath '2D Animation' in New Project
when enabled in Edit -> Plugins. Disabled by default.
"""

from charonos import app, commands


def _status(_params=None):
    return {
        "plugin": "org.charonos.viewport3d",
        "official": True,
        "navigation": "maya",
        "formats": ["fbx", "obj", "usd", "usda", "usdc", "usdz", "abc", "stl"],
    }


def activate():
    app.log("Official 3D Viewport plugin activated")
    commands.register("official.viewport3d.status", "Report official 3D Viewport plugin status", _status)


def shutdown():
    app.log("Official 3D Viewport plugin shutdown")
