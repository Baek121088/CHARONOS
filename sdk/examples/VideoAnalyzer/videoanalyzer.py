"""Video Analyzer example plugin for CHARONOS 1.2.7.

It uses only the public ``charonos`` API: read-only media metadata, a host-owned
menu item, the per-plugin logger and a registered command.
"""

import charonos
from charonos import app, commands, events, media, settings, timeline, ui


def analyze():
    clip = media.current_clip()
    result = {
        "width": int(clip.width),
        "height": int(clip.height),
        "fps": float(media.fps()),
        "frame_count": int(clip.frame_count),
        "duration": float(clip.duration),
        "codec": str(clip.codec),
        "playhead": int(media.playhead()),
        "project": str(charonos.project.name()),
        "source_count": int(media.source_count()),
        "timeline_frame": int(timeline.current_frame()),
    }
    settings.set("last_playhead", int(result["playhead"]))
    app.log("VideoAnalyzer: %dx%d %.3f fps, playhead %d" % (
        result["width"], result["height"], result["fps"], result["playhead"]))
    return result


def _on_analyze(params):
    return analyze()


def _on_menu():
    result = analyze()
    ui.show_message("Video Analyzer: %dx%d, %.3f fps" % (
        result["width"], result["height"], result["fps"]))


def activate():
    app.log("VideoAnalyzer activated")
    commands.register("videoanalyzer.analyze", "Analyze the current clip", _on_analyze)
    ui.add_menu_item("Plugins/Video Analyzer", "Analyze current clip", _on_menu)


def shutdown():
    app.log("VideoAnalyzer shutdown")
