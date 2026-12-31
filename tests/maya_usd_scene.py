"""Builds a test scene in mayapy, exports it with tools/maya/charonos_usd_export.py and writes
Maya's own reference values (world bounds per frame, joint world positions) for CHARONOS's tests.

    mayapy tests/maya_usd_scene.py <out_dir>

Scene (frames 1-24 at 24 fps):
  texCube      lambert + file texture (a .tga, so the exporter converts it to PNG)
  ballSphere   standardSurface + file texture (.png), translate animation
  armCylinder  skinned to j_root > j_mid > j_tip; ctrl_mid (NURBS circle) drives j_mid by an
               orient constraint and is animated (rotateZ 0 -> 60)
  wavePlane    blend shape, weight animated 0 -> 1 (exported as point animation)
"""

import json
import os
import struct
import sys

import maya.standalone

maya.standalone.initialize(name="python")
import maya.cmds as cmds  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.normpath(os.path.join(HERE, "..", "tools", "maya")))
import charonos_usd_export as cue  # noqa: E402


def write_tga(path, size, a, b):
    with open(path, "wb") as fh:
        fh.write(struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, size, size, 24, 0))
        for y in range(size):
            for x in range(size):
                c = a if ((x // 8) + (y // 8)) % 2 == 0 else b
                fh.write(bytes((c[2], c[1], c[0])))


def write_png(path, size, color):
    import zlib

    raw = b"".join(b"\x00" + bytes(color) * size for _ in range(size))

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    with open(path, "wb") as fh:
        fh.write(b"\x89PNG\r\n\x1a\n")
        fh.write(chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)))
        fh.write(chunk(b"IDAT", zlib.compress(raw)))
        fh.write(chunk(b"IEND", b""))


def file_node(path):
    f = cmds.shadingNode("file", asTexture=True, isColorManaged=True)
    cmds.setAttr(f + ".fileTextureName", path, type="string")
    p = cmds.shadingNode("place2dTexture", asUtility=True)
    cmds.connectAttr(p + ".outUV", f + ".uvCoord")
    cmds.connectAttr(p + ".outUvFilterSize", f + ".uvFilterSize")
    return f


def assign(shader, obj):
    sg = cmds.sets(renderable=True, noSurfaceShader=True, empty=True, name=shader + "SG")
    cmds.connectAttr(shader + ".outColor", sg + ".surfaceShader")
    cmds.sets(obj, edit=True, forceElement=sg)


def build(src_dir):
    cmds.file(new=True, force=True)
    cmds.currentUnit(time="film")
    cmds.playbackOptions(minTime=1, maxTime=24, animationStartTime=1, animationEndTime=24)
    tga = os.path.join(src_dir, "checker.tga")
    png = os.path.join(src_dir, "ball.png")
    write_tga(tga, 32, (230, 40, 40), (40, 40, 230))
    write_png(png, 16, (30, 200, 60))

    cube = cmds.polyCube(name="texCube", width=1, height=1, depth=1)[0]
    cmds.move(-3, 0.5, 0, cube)
    lam = cmds.shadingNode("lambert", asShader=True, name="cubeMat")
    cmds.connectAttr(file_node(tga) + ".outColor", lam + ".color")
    assign(lam, cube)

    ball = cmds.polySphere(name="ballSphere", radius=0.5, subdivisionsX=16, subdivisionsY=12)[0]
    std = cmds.shadingNode("standardSurface", asShader=True, name="ballMat")
    cmds.connectAttr(file_node(png) + ".outColor", std + ".baseColor")
    assign(std, ball)
    cmds.setKeyframe(ball, attribute="translateX", time=1, value=3)
    cmds.setKeyframe(ball, attribute="translateX", time=24, value=3)
    cmds.setKeyframe(ball, attribute="translateY", time=1, value=0.5)
    cmds.setKeyframe(ball, attribute="translateY", time=24, value=2.5)

    cmds.select(clear=True)
    j0 = cmds.joint(name="j_root", position=(0, 0, 0))
    j1 = cmds.joint(name="j_mid", position=(0, 2, 0))
    j2 = cmds.joint(name="j_tip", position=(0, 4, 0))
    cmds.joint(j0, edit=True, orientJoint="xyz", secondaryAxisOrient="zup", children=True)
    arm = cmds.polyCylinder(name="armCylinder", radius=0.3, height=4, subdivisionsAxis=12, subdivisionsHeight=8)[0]
    cmds.move(0, 2, 0, arm)
    cmds.makeIdentity(arm, apply=True, translate=True)
    cmds.skinCluster(j0, j1, j2, arm, toSelectedBones=True, maximumInfluences=2)
    ctrl = cmds.circle(name="ctrl_mid", normal=(0, 1, 0), radius=0.8)[0]
    cmds.matchTransform(ctrl, j1, position=True)
    cmds.makeIdentity(ctrl, apply=True, translate=True)
    cmds.xform(ctrl, worldSpace=True, pivots=cmds.xform(j1, query=True, worldSpace=True, translation=True))
    cmds.orientConstraint(ctrl, j1, maintainOffset=True)
    cmds.setAttr(ctrl + ".overrideEnabled", 1)
    cmds.setAttr(ctrl + ".overrideColor", 17)  # yellow
    cmds.setKeyframe(ctrl, attribute="rotateZ", time=1, value=0)
    cmds.setKeyframe(ctrl, attribute="rotateZ", time=24, value=60)
    rig = cmds.group(j0, arm, ctrl, name="armRig")

    plane = cmds.polyPlane(name="wavePlane", width=2, height=2, subdivisionsX=4, subdivisionsY=4)[0]
    cmds.move(0, 0, 4, plane)
    target = cmds.duplicate(plane, name="waveTarget")[0]
    cmds.move(0, 1, 0, target + ".vtx[12]", relative=True)
    bs = cmds.blendShape(target, plane, name="waveBS")[0]
    cmds.delete(target)
    cmds.setKeyframe(bs + ".w[0]", time=1, value=0)
    cmds.setKeyframe(bs + ".w[0]", time=24, value=1)
    return [cube, ball, rig, plane]


def reference(nodes):
    """Maya's own answers: world bounding box of the exported geometry and joint positions per frame."""
    meshes = [cmds.listRelatives(s, parent=True, fullPath=True)[0]
              for s in cmds.ls(type="mesh", long=True, noIntermediate=True)]
    frames = {}
    for f in (1, 12, 24):
        cmds.currentTime(f, edit=True)
        bb = cmds.exactWorldBoundingBox(meshes, ignoreInvisible=True)
        joints = {}
        for j in ("j_root", "j_mid", "j_tip"):
            joints[j] = cmds.xform(j, query=True, worldSpace=True, translation=True)
        per_mesh = {}
        for m in meshes:
            # ignoreInvisible skips the hidden bind-pose shape a skinned mesh keeps under it
            per_mesh[m.split("|")[-1]] = cmds.exactWorldBoundingBox(m, ignoreInvisible=True)
        frames[str(f)] = {"bounds": bb, "joints": joints, "meshes": per_mesh}
    return {"frames": frames, "fps": 24.0, "start": 1, "end": 24}


def main():
    out_dir = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "fixtures", "maya_usd"))
    src_dir = os.path.join(out_dir, "_maya_sources")
    if not os.path.isdir(src_dir):
        os.makedirs(src_dir)
    nodes = build(src_dir)
    cmds.file(rename=os.path.join(src_dir, "charonos_usd_test.ma"))
    cmds.select(clear=True)
    usd, info = cue.export_scene(out_dir=out_dir, selection_only=False, name="charonos_usd_test")
    ref = reference(nodes)
    ref["export"] = {k: v for k, v in info.items() if k != "roots"}
    for key in ("usd", "rig"):  # file names only: the fixture is checked in
        if ref["export"].get(key):
            ref["export"][key] = os.path.basename(ref["export"][key])
    with open(os.path.join(out_dir, "maya_reference.json"), "w") as fh:
        json.dump(ref, fh, indent=1)
    print("EXPORTED", usd)
    print(json.dumps(info, indent=1))


if __name__ == "__main__":
    try:
        main()
    finally:
        maya.standalone.uninitialize()
