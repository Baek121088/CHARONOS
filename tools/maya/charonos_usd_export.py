"""CHARONOS: one-click Maya -> USD -> CHARONOS 3D viewport.

send_to_charonos() exports the selection (or the whole scene when nothing is selected) to a
text USD file with mayaUSD, makes the folder self-contained (textures copied next to it and
converted to PNG when CHARONOS could not read them), writes the rig controllers CHARONOS can
pose with, and opens the file in CHARONOS (an open CHARONOS takes it over; otherwise one starts).

What goes into the file:
  - meshes with UVs, normals and UsdPreviewSurface materials (base colour textures)
  - transform animation, skeletons (UsdSkel joints + skin weights + joint animation)
  - any other deformation (blend shapes, lattices, cloth...) baked as point animation
  - <name>.charonos_rig.json: NURBS curve controllers and the joint each one drives, with their
    shape in that joint's space (CHARONOS draws them and rotates the joint when one is dragged)

Works in an interactive Maya and in mayapy (tests): nothing here needs the UI.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import time

import maya.cmds as cmds

RIG_SUFFIX = ".charonos_rig.json"
# What CHARONOS (Qt) reads as is; anything else is converted to PNG.
READABLE_TEXTURES = {".png", ".jpg", ".jpeg", ".bmp"}
EXE_OPTION_VAR = "charonosExecutablePath"


# ------------------------------------------------------------------------------------------ paths

def _here():
    try:
        return os.path.dirname(os.path.abspath(__file__))
    except NameError:  # pragma: no cover - Maya can run files without __file__
        return ""


def default_export_root():
    docs = os.path.join(os.path.expanduser("~"), "Documents")
    if not os.path.isdir(docs):
        docs = os.path.expanduser("~")
    return os.path.join(docs, "CHARONOS", "Maya Exports")


def _safe_name(text):
    text = re.sub(r"[^A-Za-z0-9_.-]+", "_", text or "").strip("._")
    return text or "untitled"


def scene_name():
    path = cmds.file(query=True, sceneName=True) or ""
    return _safe_name(os.path.splitext(os.path.basename(path))[0] if path else "untitled")


def find_charonos_executable():
    """CHARONOS.exe: the remembered one, else the one this plug-in was installed with (tools/maya)."""
    if cmds.optionVar(exists=EXE_OPTION_VAR):
        path = cmds.optionVar(query=EXE_OPTION_VAR)
        if path and os.path.isfile(path):
            return path
    here = _here()
    for rel in ("../../CHARONOS.exe", "../CHARONOS.exe", "../../build/CHARONOS.exe"):
        path = os.path.normpath(os.path.join(here, rel))
        if os.path.isfile(path):
            return path
    return ""


def set_charonos_executable(path):
    cmds.optionVar(stringValue=(EXE_OPTION_VAR, path or ""))


# ------------------------------------------------------------------------------------------ export

def _export_roots(selection_only):
    """Top-level transforms to export (selected ones, or every visible DAG root)."""
    if selection_only:
        sel = cmds.ls(selection=True, long=True, type="transform") or []
        # A selected shape stands for its transform.
        for shape in cmds.ls(selection=True, long=True, shapes=True) or []:
            parent = cmds.listRelatives(shape, parent=True, fullPath=True)
            if parent:
                sel.append(parent[0])
        # Keep only the outermost: children go along with their parent.
        sel = sorted(set(sel), key=len)
        roots = []
        for node in sel:
            if not any(node.startswith(r + "|") for r in roots):
                roots.append(node)
        return roots
    cameras = set()
    for cam in cmds.ls(type="camera", long=True) or []:
        cameras.update(cmds.listRelatives(cam, parent=True, fullPath=True) or [])
    roots = []
    for node in cmds.ls(assemblies=True, long=True) or []:
        if node in cameras:
            continue
        roots.append(node)
    return roots


def _frame_range():
    start = cmds.playbackOptions(query=True, minTime=True)
    end = cmds.playbackOptions(query=True, maxTime=True)
    return float(start), float(max(start, end))


def _scene_fps():
    unit = cmds.currentUnit(query=True, time=True)
    table = {"game": 15.0, "film": 24.0, "pal": 25.0, "ntsc": 30.0, "show": 48.0, "palf": 50.0, "ntscf": 60.0}
    if unit in table:
        return table[unit]
    m = re.match(r"([0-9.]+)fps", unit)
    return float(m.group(1)) if m else 24.0


def export_usd(path, roots, frame_range):
    if not cmds.pluginInfo("mayaUsdPlugin", query=True, loaded=True):
        cmds.loadPlugin("mayaUsdPlugin", quiet=True)
    start, end = frame_range
    animated = end > start
    kwargs = dict(
        file=path,
        exportRoots=roots,
        defaultUSDFormat="usda",          # text: CHARONOS reads it without the USD libraries
        exportUVs=True,
        exportDisplayColor=True,
        exportColorSets=False,
        exportVisibility=True,
        exportInstances=False,            # plain meshes (CHARONOS does not resolve instancing)
        exportSkels="auto",
        exportSkin="auto",
        exportBlendShapes=False,          # blend shapes come out as point animation instead
        shadingMode="useRegistry",
        convertMaterialsTo=["UsdPreviewSurface"],
        exportMaterials=True,
        exportAssignedMaterials=True,
        mergeTransformAndShape=True,
        stripNamespaces=True,
        eulerFilter=True,
        staticSingleSample=True,
        worldspace=False,
        exportRelativeTextures="absolute",  # made relative below, after copying
        defaultMeshScheme="none",           # polygons as modelled (no subdivision)
    )
    if animated:
        kwargs.update(frameRange=(start, end), frameStride=1.0, animationType="timesamples")
    cmds.mayaUSDExport(**kwargs)
    return path


# ------------------------------------------------------------------------------------------ textures

def _convert_to_png(src, dst):
    import maya.api.OpenMaya as om

    img = om.MImage()
    img.readFromFile(src)
    img.writeToFile(dst, "png")


def localize_textures(usd_path):
    """Copies every texture the file uses into <folder>/textures (PNG when needed), relative paths."""
    from pxr import Sdf, Usd, UsdShade

    folder = os.path.dirname(usd_path)
    tex_dir = os.path.join(folder, "textures")
    stage = Usd.Stage.Open(usd_path)
    done = {}
    report = []
    for prim in stage.Traverse():
        if not prim.IsA(UsdShade.Shader):
            continue
        shader = UsdShade.Shader(prim)
        if (shader.GetIdAttr().Get() or "") != "UsdUVTexture":
            continue
        inp = shader.GetInput("file")
        if not inp:
            continue
        asset = inp.Get()
        if asset is None:
            continue
        src = asset.resolvedPath or asset.path
        if not src:
            continue
        if not os.path.isabs(src):
            src = os.path.normpath(os.path.join(folder, src))
        if "<UDIM>" in src or "<udim>" in src.lower():
            src = re.sub(r"<UDIM>", "1001", src, flags=re.IGNORECASE)
        if src not in done:
            if not os.path.isfile(src):
                report.append("missing texture: %s" % src)
                done[src] = None
            else:
                if not os.path.isdir(tex_dir):
                    os.makedirs(tex_dir)
                base, ext = os.path.splitext(os.path.basename(src))
                ext = ext.lower()
                name = _safe_name(base)
                if ext in READABLE_TEXTURES:
                    dst_name = name + ext
                else:
                    dst_name = name + ".png"
                # Two different files with one name: number them.
                n = 1
                used = set(v for v in done.values() if v)
                while dst_name in used:
                    n += 1
                    dst_name = "%s_%d%s" % (name, n, os.path.splitext(dst_name)[1])
                dst = os.path.join(tex_dir, dst_name)
                try:
                    if ext in READABLE_TEXTURES:
                        shutil.copy2(src, dst)
                    else:
                        _convert_to_png(src, dst)
                    done[src] = dst_name
                except Exception as exc:  # noqa: BLE001 - one bad texture must not stop the export
                    report.append("texture %s: %s" % (src, exc))
                    done[src] = None
        if done.get(src):
            inp.Set(Sdf.AssetPath("./textures/" + done[src]))
    stage.GetRootLayer().Save()
    return report


# ------------------------------------------------------------------------------------------ rig

def _short(node):
    return node.split("|")[-1].split(":")[-1]


def _skeleton_joint_tokens(usd_path):
    """{maya joint short name: (skeleton prim path, joint token)} from the exported file."""
    from pxr import Usd, UsdSkel

    stage = Usd.Stage.Open(usd_path)
    out = {}
    for prim in stage.Traverse():
        if not prim.IsA(UsdSkel.Skeleton):
            continue
        joints = UsdSkel.Skeleton(prim).GetJointsAttr().Get() or []
        for token in joints:
            out.setdefault(str(token).split("/")[-1], (str(prim.GetPath()), str(token)))
    return out


def _driven_joints(ctrl):
    """Joints a controller drives: constraints targeting it, direct rotate connections, children."""
    joints = []

    def add(node):
        if node and cmds.objectType(node) == "joint" and node not in joints:
            joints.append(node)

    for con in set(cmds.listConnections(ctrl, type="constraint", source=False, destination=True) or []):
        for j in cmds.listConnections(con, type="joint", source=False, destination=True) or []:
            add(j)
    for attr in ("rotate", "rotateX", "rotateY", "rotateZ", "translate"):
        if cmds.attributeQuery(attr, node=ctrl, exists=True):
            for j in cmds.listConnections(ctrl + "." + attr, source=False, destination=True, skipConversionNodes=True) or []:
                add(j)
    # Joints parented directly under the controller follow it.
    for child in cmds.listRelatives(ctrl, children=True, type="joint", fullPath=True) or []:
        add(child)
    return joints


def _mat_mul_point(m, p):
    # Maya matrices are row-major with translation in the last row.
    x, y, z = p
    return (x * m[0] + y * m[4] + z * m[8] + m[12],
            x * m[1] + y * m[5] + z * m[9] + m[13],
            x * m[2] + y * m[6] + z * m[10] + m[14])


# Maya's default index colours (Display > Color Settings), for batch mode where colorIndex is absent.
_INDEX_COLORS = [
    None, (0, 0, 0), (0.25, 0.25, 0.25), (0.6, 0.6, 0.6), (0.608, 0, 0.157), (0, 0.016, 0.376), (0, 0, 1),
    (0, 0.275, 0.098), (0.149, 0, 0.263), (0.784, 0, 0.784), (0.541, 0.282, 0.2), (0.247, 0.137, 0.122),
    (0.6, 0.149, 0), (1, 0, 0), (0, 1, 0), (0, 0.255, 0.6), (1, 1, 1), (1, 1, 0), (0.392, 0.863, 1),
    (0.263, 1, 0.639), (1, 0.69, 0.69), (0.894, 0.675, 0.475), (1, 1, 0.388), (0, 0.6, 0.329),
    (0.631, 0.416, 0.188), (0.62, 0.627, 0.188), (0.408, 0.627, 0.188), (0.188, 0.631, 0.365),
    (0.188, 0.627, 0.627), (0.188, 0.404, 0.631), (0.435, 0.188, 0.631), (0.631, 0.188, 0.416),
]


def _index_color(idx):
    try:
        rgb = cmds.colorIndex(idx, query=True)
        if rgb:
            return [round(float(c), 4) for c in rgb]
    except (RuntimeError, TypeError):
        pass
    if 0 < idx < len(_INDEX_COLORS):
        return list(_INDEX_COLORS[idx])
    return None


def _invert(m):
    import maya.api.OpenMaya as om

    return list(om.MMatrix(m).inverse())


def export_rig(usd_path, roots, frame):
    """Writes <file>.charonos_rig.json with the controllers driving exported joints."""
    tokens = _skeleton_joint_tokens(usd_path)
    if not tokens:
        return None
    current = cmds.currentTime(query=True)
    cmds.currentTime(frame, edit=True)
    controllers = []
    try:
        curve_shapes = cmds.ls(type="nurbsCurve", long=True, noIntermediate=True) or []
        for shape in curve_shapes:
            if roots and not any(shape.startswith(r + "|") or shape == r for r in roots) and not _rig_reaches(shape, roots):
                continue
            ctrl = cmds.listRelatives(shape, parent=True, fullPath=True)[0]
            for joint in _driven_joints(ctrl):
                key = _short(joint)
                if key not in tokens:
                    continue
                skel_path, token = tokens[key]
                joint_inv = _invert(cmds.xform(joint, query=True, worldSpace=True, matrix=True))
                spans = cmds.getAttr(shape + ".spans")
                degree = cmds.getAttr(shape + ".degree")
                form = cmds.getAttr(shape + ".form")  # 0 open, 1 closed, 2 periodic
                samples = max(8, spans * 8)
                umin = cmds.getAttr(shape + ".minValue")
                umax = cmds.getAttr(shape + ".maxValue")
                pts = []
                for i in range(samples + (0 if form else 1)):
                    u = umin + (umax - umin) * i / float(samples)
                    world = cmds.pointOnCurve(shape, parameter=u, position=True)
                    pts.append([round(v, 6) for v in _mat_mul_point(joint_inv, world)])
                color = None
                for node in (shape, ctrl):
                    if cmds.getAttr(node + ".overrideEnabled"):
                        if cmds.getAttr(node + ".overrideRGBColors"):
                            color = list(cmds.getAttr(node + ".overrideColorRGB")[0])
                        else:
                            idx = cmds.getAttr(node + ".overrideColor")
                            if idx > 0:
                                color = _index_color(idx)
                        break
                controllers.append({
                    "name": _short(ctrl),
                    "skeleton": skel_path,
                    "joint": token,
                    "closed": bool(form),
                    "degree": degree,
                    "color": color,
                    "points": pts,
                })
                break  # one joint per controller curve
    finally:
        cmds.currentTime(current, edit=True)
    rig = {"version": 1, "frame": frame, "controllers": controllers}
    rig_path = os.path.splitext(usd_path)[0] + RIG_SUFFIX
    with open(rig_path, "w") as fh:
        json.dump(rig, fh, indent=1)
    return rig_path


def _rig_reaches(shape, roots):
    """A controller outside the exported roots still counts when it drives one of their joints."""
    ctrl = cmds.listRelatives(shape, parent=True, fullPath=True)[0]
    for joint in _driven_joints(ctrl):
        full = (cmds.ls(joint, long=True) or [""])[0]
        if any(full.startswith(r + "|") or full == r for r in roots):
            return True
    return False


# ------------------------------------------------------------------------------------------ entry

def export_scene(out_dir=None, selection_only=None, name=None):
    """Exports and returns (usd_path, info dict). selection_only None = selection if any."""
    if selection_only is None:
        selection_only = bool(cmds.ls(selection=True))
    roots = _export_roots(selection_only)
    if not roots:
        raise RuntimeError("Nothing to export: select objects, or have some in the scene.")
    name = _safe_name(name or scene_name())
    if out_dir is None:
        out_dir = os.path.join(default_export_root(), "%s_%s" % (name, time.strftime("%Y%m%d_%H%M%S")))
    if not os.path.isdir(out_dir):
        os.makedirs(out_dir)
    usd_path = os.path.join(out_dir, name + ".usda")
    frames = _frame_range()
    export_usd(usd_path, roots, frames)
    report = localize_textures(usd_path)
    rig_path = export_rig(usd_path, roots, frames[0])
    info = {
        "usd": usd_path,
        "rig": rig_path,
        "roots": roots,
        "frames": frames,
        "fps": _scene_fps(),
        "warnings": report,
    }
    return usd_path, info


def open_in_charonos(usd_path, exe=None):
    exe = exe or find_charonos_executable()
    if not exe:
        raise RuntimeError("CHARONOS.exe was not found. Use CHARONOS > Set CHARONOS Location... once.")
    flags = 0
    if sys.platform == "win32":
        flags = 0x00000008 | 0x00000200  # DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP
    subprocess.Popen([exe, "--open-3d", usd_path], close_fds=True, creationflags=flags)
    return exe


def send_to_charonos(*_args):
    """Menu / shelf entry: export (selection, or everything) and open it in CHARONOS."""
    try:
        cmds.waitCursor(state=True)
    except RuntimeError:
        pass
    try:
        usd_path, info = export_scene()
    finally:
        try:
            cmds.waitCursor(state=False)
        except RuntimeError:
            pass
    for w in info["warnings"]:
        cmds.warning("CHARONOS: " + w)
    try:
        open_in_charonos(usd_path)
    except RuntimeError as exc:
        cmds.warning("CHARONOS: %s (exported to %s)" % (exc, usd_path))
        return usd_path
    message = "Sent to CHARONOS: %s" % os.path.basename(usd_path)
    try:
        cmds.inViewMessage(assistMessage=message, position="topCenter", fade=True)
    except RuntimeError:
        print(message)
    return usd_path
