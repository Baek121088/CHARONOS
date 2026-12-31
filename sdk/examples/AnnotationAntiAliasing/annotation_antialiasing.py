"""Annotation Anti-Aliasing plugin.

The manifest entry point is ``annotation_antialiasing:activate``. The loader
imports this module, calls ``activate()`` with no arguments, and calls
``shutdown()`` on unload.

The plugin changes the host's annotation render hint through the public
``charonos.annotation`` API, so the toggle has a visible effect on the canvas
and on exported frames. The choice is persisted by the host and restored on
the next launch.
"""

import charonos
from charonos import annotation, app, commands, settings, ui


def _enabled():
    return bool(annotation.antialiasing())


def _status(_params=None):
    return {
        "enabled": _enabled(),
        "project": str(charonos.project.name()),
    }


def _apply(enabled):
    annotation.set_antialiasing(bool(enabled))
    settings.set("enabled", bool(enabled))
    app.log("AnnotationAntiAliasing enabled=%s" % bool(enabled))
    ui.show_message("Annotation Anti-Aliasing: %s" % ("on" if enabled else "off"))
    return _status()


def _toggle():
    return _apply(not _enabled())


def activate():
    settings.set("activated", True)
    # Keep the plugin's own mirror in sync with the host preference.
    settings.set("enabled", _enabled())
    app.log("AnnotationAntiAliasing activated")
    commands.register("annotationantialiasing.status", "Report anti-aliasing state", _status)
    commands.register("annotationantialiasing.toggle", "Toggle anti-aliasing", lambda _p: _toggle())
    ui.add_menu_item("Plugins/Annotation Anti-Aliasing", "Toggle anti-aliasing", _toggle)


def shutdown():
    app.log("AnnotationAntiAliasing shutdown")
