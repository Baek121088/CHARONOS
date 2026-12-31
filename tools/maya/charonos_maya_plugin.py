"""CHARONOS plug-in for Autodesk Maya.

Load it once from Maya's Plug-in Manager (Windows > Settings/Preferences > Plug-in Manager >
Browse..., pick this file, tick "Auto load"), or paste the setup script CHARONOS copies from its
Maya menu into Maya's Script Editor. It adds a "CHARONOS" menu to Maya's main window:

    CHARONOS > Send to CHARONOS (USD)       one click: the selection (or the whole scene when
                                            nothing is selected) goes to CHARONOS's 3D viewport
                                            as USD with textures, animation, skeleton and
                                            controllers
    CHARONOS > Send Selection Only / Send Whole Scene
    CHARONOS > Add Shelf Button             a "CHR" button on the current shelf doing the same
    CHARONOS > Set CHARONOS Location...     pick CHARONOS.exe (found by itself when this plug-in
                                            runs from CHARONOS's tools/maya folder)
    CHARONOS > Open Export Folder

The exporter (charonos_usd_export.py) lives next to this file; the plug-in puts this folder on
sys.path, so nothing has to be copied into Maya's own folders. It needs Maya's USD plug-in
(mayaUsdPlugin), which it loads when it is not loaded yet.
"""

import os
import sys

import maya.api.OpenMaya as om

MENU_NAME = "CHARONOS_MainMenu"
SHELF_BUTTON_LABEL = "CHARONOS"
PLUGIN_VERSION = "1.2.9"
# Maya runs plug-in files without __file__; initializePlugin sets the folder from loadPath().
_STATE = {"here": ""}


def maya_useNewAPI():  # noqa: N802 - Maya looks this name up
    """Tells Maya this plug-in uses the Python API 2.0."""


def _ensure_path():
    here = _STATE["here"]
    if here and here not in sys.path:
        sys.path.insert(0, here)


def _exporter():
    _ensure_path()
    import charonos_usd_export

    return charonos_usd_export


def _ensure_usd_plugin():
    import maya.cmds as cmds

    if not cmds.pluginInfo("mayaUsdPlugin", query=True, loaded=True):
        cmds.loadPlugin("mayaUsdPlugin", quiet=True)


def _send(selection_only):
    import maya.cmds as cmds

    try:
        _ensure_usd_plugin()
    except RuntimeError:
        cmds.warning("CHARONOS: Maya's USD plug-in (mayaUsdPlugin) could not be loaded.")
        return None
    exporter = _exporter()
    try:
        cmds.waitCursor(state=True)
    except RuntimeError:
        pass
    try:
        usd_path, info = exporter.export_scene(selection_only=selection_only)
    except Exception as exc:  # shown to the user, not raised into Maya's menu code
        cmds.warning("CHARONOS: export failed: %s" % exc)
        return None
    finally:
        try:
            cmds.waitCursor(state=False)
        except RuntimeError:
            pass
    for w in info["warnings"]:
        cmds.warning("CHARONOS: " + w)
    try:
        exporter.open_in_charonos(usd_path)
    except Exception as exc:
        cmds.warning("CHARONOS: %s (exported to %s)" % (exc, usd_path))
        return usd_path
    message = "Sent to CHARONOS: %s" % os.path.basename(usd_path)
    try:
        cmds.inViewMessage(assistMessage=message, position="topCenter", fade=True)
    except RuntimeError:
        print(message)
    return usd_path


def send_to_charonos(*_args):
    """Selection when something is selected, else the whole scene."""
    return _send(None)


def send_selection(*_args):
    return _send(True)


def send_scene(*_args):
    return _send(False)


def set_charonos_location(*_args):
    import maya.cmds as cmds

    exporter = _exporter()
    start = os.path.dirname(exporter.find_charonos_executable() or "") or None
    picked = cmds.fileDialog2(caption="Locate CHARONOS.exe", fileMode=1, startingDirectory=start,
                              fileFilter="CHARONOS (CHARONOS.exe);;Programs (*.exe)")
    if picked:
        exporter.set_charonos_executable(os.path.normpath(picked[0]))
        _build_menu()


def open_export_folder(*_args):
    exporter = _exporter()
    folder = exporter.default_export_root()
    if not os.path.isdir(folder):
        os.makedirs(folder)
    if sys.platform == "win32":
        os.startfile(folder)  # noqa: S606 - the user's own folder


def add_shelf_button(*_args):
    import maya.cmds as cmds
    import maya.mel as mel

    shelf_top = mel.eval("$charonosShelfTmp = $gShelfTopLevel")
    shelf = cmds.tabLayout(shelf_top, query=True, selectTab=True)
    if not shelf:
        cmds.warning("CHARONOS: no shelf is open.")
        return
    for child in cmds.shelfLayout(shelf, query=True, childArray=True) or []:
        if cmds.shelfButton(child, exists=True) and \
                cmds.shelfButton(child, query=True, label=True) == SHELF_BUTTON_LABEL:
            cmds.deleteUI(child)
    here = _STATE["here"].replace("\\", "/")
    command = ("import sys\n"
               "p = r'%s'\n"
               "if p not in sys.path: sys.path.insert(0, p)\n"
               "import charonos_maya_plugin\n"
               "charonos_maya_plugin.send_to_charonos()\n") % here
    cmds.shelfButton(parent=shelf, label=SHELF_BUTTON_LABEL, imageOverlayLabel="CHR",
                     image1="pythonFamily.png", sourceType="python", command=command,
                     annotation="Send the selection (or the whole scene) to CHARONOS as USD")
    cmds.inViewMessage(assistMessage="CHARONOS button added to the %s shelf" % shelf,
                       position="topCenter", fade=True)


def _build_menu():
    import maya.cmds as cmds
    import maya.mel as mel

    _remove_menu()
    main_window = mel.eval("$charonosTmp = $gMainWindow")
    cmds.menu(MENU_NAME, label="CHARONOS", parent=main_window, tearOff=True)
    cmds.menuItem(label="Send to CHARONOS (USD)", parent=MENU_NAME, command=send_to_charonos,
                  annotation="Export the selection (or the whole scene) as USD and open it in CHARONOS's 3D viewport")
    cmds.menuItem(label="Send Selection Only", parent=MENU_NAME, command=send_selection)
    cmds.menuItem(label="Send Whole Scene", parent=MENU_NAME, command=send_scene)
    cmds.menuItem(divider=True, parent=MENU_NAME)
    cmds.menuItem(label="Add Shelf Button", parent=MENU_NAME, command=add_shelf_button)
    cmds.menuItem(label="Set CHARONOS Location...", parent=MENU_NAME, command=set_charonos_location)
    cmds.menuItem(label="Open Export Folder", parent=MENU_NAME, command=open_export_folder)
    cmds.menuItem(divider=True, parent=MENU_NAME)
    exe = ""
    try:
        exe = _exporter().find_charonos_executable()
    except Exception:  # the exporter could not be imported: shown below
        pass
    cmds.menuItem(label="CHARONOS: " + (exe or "not found - use Set CHARONOS Location..."),
                  enable=False, parent=MENU_NAME)


def _remove_menu():
    import maya.cmds as cmds

    if cmds.menu(MENU_NAME, exists=True):
        cmds.deleteUI(MENU_NAME, menu=True)


def initializePlugin(plugin):  # noqa: N802 - Maya entry point
    fn = om.MFnPlugin(plugin, "CHARONOS", PLUGIN_VERSION, "Any")
    _STATE["here"] = os.path.normpath(fn.loadPath())
    _ensure_path()
    import maya.cmds as cmds

    if not cmds.about(batch=True):
        import maya.utils

        maya.utils.executeDeferred(_build_menu)  # the main window exists once startup is done


def uninitializePlugin(plugin):  # noqa: N802 - Maya entry point
    om.MFnPlugin(plugin)
    import maya.cmds as cmds

    if not cmds.about(batch=True):
        _remove_menu()
