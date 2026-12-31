"""Production TestPlugin for CHARONOS 1.2.7.

Manifest entry point: ``testplugin:activate``. The loader imports this module,
calls ``activate()`` with no arguments, and calls ``shutdown()`` on unload.
"""

from charonos import app, commands, settings, ui


def _ping(_params=None):
    app.log("TestPlugin command executed")
    return {"ok": True, "message": "TestPlugin command executed"}


def _on_menu():
    result = commands.execute("testplugin.ping", {})
    message = str(result.get("message", "TestPlugin command executed"))
    settings.set("last_action", message)
    app.log("TestPlugin menu executed: " + message)
    ui.show_message(message)


def activate():
    settings.set("activated", True)
    app.log("TestPlugin activate() executed")
    commands.register("testplugin.ping", "Run the TestPlugin command", _ping)
    panel = ui.add_dock("TestPlugin")
    ui.add_button(panel, "Run TestPlugin", _on_menu)


def shutdown():
    app.log("TestPlugin shutdown() executed")