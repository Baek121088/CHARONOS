"""Builds Alembic test scenes in Maya 2025 (mayapy) and writes per-frame world-space vertex truth.

Run:  mayapy tests/abc_maya_reference.py <out_dir>

Scenes:
  simple.abc      animated cube + static sphere + plane, AbcExport -worldSpace (Item #19 E2E scene)
  hierarchy.abc   animated parent groups (rotate order, pivots, non-uniform scale), a deforming
                  mesh (nonLinear bend), an inheritsTransform=0 child; exported WITHOUT -worldSpace
                  so the reader must evaluate the Xform hierarchy itself.
Truth: Maya's own world vertex positions (cmds.xform worldSpace) for every frame, plus the
PyAlembic world positions for an independent cross-check of the file contents.
"""

import json
import os
import sys

import maya.standalone

maya.standalone.initialize(name="python")
import maya.cmds as cmds  # noqa: E402

OUT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
os.makedirs(OUT, exist_ok=True)
cmds.loadPlugin("AbcExport", quiet=True)
FIRST, LAST = 1, 48


def meshes():
    return sorted(cmds.listRelatives(cmds.ls(type="mesh", noIntermediate=True), parent=True, fullPath=True) or [])


def truth():
    frames = []
    for f in range(FIRST, LAST + 1):
        cmds.currentTime(f, edit=True, update=True)
        pts = []
        for m in meshes():
            v = cmds.xform(m + ".vtx[*]", query=True, worldSpace=True, translation=True)
            pts.extend([v[i], v[i + 1], v[i + 2]] for i in range(0, len(v), 3))
        frames.append(pts)
    return frames


def export(name, world_space):
    path = os.path.join(OUT, name).replace("\\", "/")
    roots = " ".join("-root %s" % r for r in cmds.ls(assemblies=True) if not cmds.listRelatives(r, shapes=True, type="camera"))
    flags = "-frameRange %d %d -uvWrite %s%s -file %s" % (FIRST, LAST, "-worldSpace " if world_space else "", roots, path)
    cmds.AbcExport(j=flags)
    return path


def key(node, attr, pairs):
    for t, v in pairs:
        cmds.setKeyframe(node, attribute=attr, time=t, value=v)


def scene_simple():
    cmds.file(new=True, force=True)
    cmds.currentUnit(time="film")
    box = cmds.polyCube(name="box", width=2, height=1, depth=1.5)[0]
    key(box, "translateX", [(1, -3), (48, 3)])
    key(box, "translateY", [(1, 0.5), (24, 2.5), (48, 0.5)])
    key(box, "rotateY", [(1, 0), (48, 180)])
    ball = cmds.polySphere(name="ball", radius=0.8)[0]
    cmds.move(0, 0.8, -2, ball)
    cmds.polyPlane(name="ground", width=10, height=10, subdivisionsX=2, subdivisionsY=2)
    return export("simple.abc", True)


def scene_hierarchy():
    cmds.file(new=True, force=True)
    cmds.currentUnit(time="film")
    rig = cmds.group(empty=True, name="rig")
    cmds.setAttr(rig + ".rotateOrder", 4)  # yxz
    cmds.xform(rig, rotatePivot=(1, 0, 0.5), scalePivot=(0.5, 0.2, 0))
    cmds.setAttr(rig + ".scale", 1.5, 0.75, 1.2)
    key(rig, "rotateY", [(1, 0), (48, 90)])
    key(rig, "rotateX", [(1, 0), (48, 25)])
    key(rig, "translateZ", [(1, 0), (24, 2), (48, -1)])

    arm = cmds.group(empty=True, name="arm", parent=rig)
    cmds.setAttr(arm + ".rotateOrder", 2)  # zxy
    cmds.xform(arm, rotatePivot=(0, 1, 0))
    cmds.setAttr(arm + ".translate", 2, 0.5, 0)
    key(arm, "rotateZ", [(1, -30), (48, 45)])
    key(arm, "scaleY", [(1, 1), (48, 2)])

    cube = cmds.polyCube(name="armCube", width=0.5, height=2, depth=0.5)[0]
    cube = cmds.parent(cube, arm)[0]
    cmds.setAttr(cube + ".translate", 0, 1, 0)
    cmds.setAttr(cube + ".rotate", 10, 20, 30)

    tube = cmds.polyCylinder(name="bendy", radius=0.3, height=4, subdivisionsAxis=12, subdivisionsHeight=16)[0]
    tube = cmds.parent(tube, rig)[0]
    cmds.setAttr(tube + ".translate", -2, 2, 0)
    bend, handle = cmds.nonLinear(tube, type="bend", curvature=0)
    key(bend, "curvature", [(1, 0), (48, 120)])

    free = cmds.polyCone(name="freeCone", radius=0.5, height=1)[0]
    free = cmds.parent(free, arm)[0]
    cmds.setAttr(free + ".inheritsTransform", 0)
    key(free, "translateX", [(1, 4), (48, 6)])
    cmds.setAttr(free + ".translateY", 0.5)

    cmds.polyPlane(name="floor", width=12, height=12, subdivisionsX=3, subdivisionsY=3)
    return export("hierarchy.abc", False)


def pyalembic_world(path):
    from alembic import Abc, AbcGeom
    import imath

    arc = Abc.IArchive(path)
    frames = []
    for i in range(LAST - FIRST + 1):
        sel = Abc.ISampleSelector((FIRST + i) / 24.0)
        pts = []

        def walk(obj, parent):
            m = parent
            if AbcGeom.IXform.matches(obj.getHeader()):
                s = AbcGeom.IXform(obj, Abc.WrapExistingFlag.kWrapExisting).getSchema().getValue(sel)
                local = s.getMatrix()
                m = local * parent if s.getInheritsXforms() else local
            elif AbcGeom.IPolyMesh.matches(obj.getHeader()):
                P = AbcGeom.IPolyMesh(obj, Abc.WrapExistingFlag.kWrapExisting).getSchema().getValue(sel).getPositions()
                for p in P:
                    w = imath.V3d(p[0], p[1], p[2]) * m
                    pts.append([w[0], w[1], w[2]])
            for c in range(obj.getNumChildren()):
                walk(obj.getChild(c), m)

        walk(arc.getTop(), imath.M44d())
        frames.append(pts)
    return frames


report = {}
for build in (scene_simple, scene_hierarchy):
    path = build()
    report[os.path.basename(path)] = {"path": path, "maya": truth(), "pyalembic": pyalembic_world(path),
                                      "fps": 24.0, "first": FIRST}
with open(os.path.join(OUT, "abc_truth.json"), "w") as f:
    json.dump(report, f)
print(json.dumps({k: {"maya_verts": len(v["maya"][0]), "abc_verts": len(v["pyalembic"][0])} for k, v in report.items()}))
maya.standalone.uninitialize()
