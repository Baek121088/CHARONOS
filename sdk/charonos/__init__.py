"""CHARONOS public plugin API v1.

The host embeds the native ``_charonos`` module. This package only re-exports
its namespaces so plugins can ``import charonos`` and use ``charonos.media`` etc.
"""

from _charonos import annotation, app, commands, events, export, media, project, settings, tasks, timeline, ui

API_VERSION = 1
__version__ = "1.0.0"

__all__ = [
    "annotation",
    "app",
    "commands",
    "events",
    "export",
    "media",
    "project",
    "settings",
    "tasks",
    "timeline",
    "ui",
    "API_VERSION",
]