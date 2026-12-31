"""Item #20: Maya 2025 AbcExport Alembic files must display and play in CHARONOS exactly as in Maya.

1) mayapy tests/abc_maya_reference.py <dir>   -> <dir>/simple.abc, hierarchy.abc, abc_truth.json
2) python tests/abc_verify.py <build_dir> <dir> [extra.abc=truthKey ...]

Drives the real CHARONOS GUI (live_sync_gui_harness): opens each file, scrubs every frame, dumps the
rendered vertex positions and compares them (both directions, nearest neighbour) with Maya's own
world-space vertices at the same frame. Writes <dir>/abc_verify_report.json.
"""

import json
import math
import os
import subprocess
import sys

BUILD = os.path.abspath(sys.argv[1])
DIR = os.path.abspath(sys.argv[2])
TOL = 1e-4  # world units; float32 render positions vs Maya doubles


def harness():
    env = dict(os.environ)
    env["PATH"] = r"C:\Qt\6.10.3\msvc2022_64\bin;C:\dev\ffmpeg\bin;" + env["PATH"]
    p = subprocess.Popen([os.path.join(BUILD, "live_sync_gui_harness.exe")], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, text=True, env=env, cwd=BUILD)

    def call(cmd):
        if cmd:
            p.stdin.write(cmd + "\n")
            p.stdin.flush()
        while True:
            line = p.stdout.readline()
            if not line:
                raise RuntimeError("harness exited")
            if line.startswith("R "):
                return json.loads(line[2:])

    call("")  # ready
    return p, call


class Grid:
    def __init__(self, pts, cell=0.05):
        self.cell, self.g = cell, {}
        for p in pts:
            self.g.setdefault(self.k(p), []).append(p)

    def k(self, p):
        return tuple(int(math.floor(c / self.cell)) for c in p)

    def nearest(self, p):
        kx, ky, kz = self.k(p)
        best = math.inf
        for r in range(0, 64):
            for dx in range(-r, r + 1):
                for dy in range(-r, r + 1):
                    for dz in range(-r, r + 1):
                        if max(abs(dx), abs(dy), abs(dz)) != r:
                            continue
                        for q in self.g.get((kx + dx, ky + dy, kz + dz), ()):
                            best = min(best, math.dist(p, q))
            if best <= r * self.cell:
                return best
        return best


def normal_check(rows):
    """simple scene: ground grid points face +Y; the static ball's normals point away from its centre."""
    bad = 0
    for x, y, z, nx, ny, nz in rows:
        if abs(y) < 1e-6 and min(abs(abs(x) - 5), abs(x)) < 1e-6 and min(abs(abs(z) - 5), abs(z)) < 1e-6:
            bad += ny < 0.999
        d = (x, y - 0.8, z + 2.0)
        r = math.sqrt(sum(c * c for c in d))
        if abs(r - 0.8) < 1e-3:
            bad += (d[0] * nx + d[1] * ny + d[2] * nz) / r < 0.95
    return bad


def compare(rendered, truth):
    gt, gr = Grid(truth), Grid(rendered)
    a = max(gt.nearest(p) for p in rendered)  # every rendered vertex lies on a Maya vertex
    b = max(gr.nearest(p) for p in truth)  # every Maya vertex is rendered
    return max(a, b)


def main():
    truth = json.load(open(os.path.join(DIR, "abc_truth.json")))
    cases = [(v["path"], k) for k, v in truth.items()]
    for extra in sys.argv[3:]:
        path, key = extra.split("=")
        cases.append((os.path.abspath(path), key))
    p, call = harness()
    report = {"cases": [], "tol": TOL}
    ok_all = call("enable")["ok"]
    for path, key in cases:
        t = truth[key]
        o = call("open " + path)
        info = call("meshinfo")
        frames = len(t["maya"])
        errs, errs_abc, normal_errs = [], [], []
        for f in range(frames):
            call("scrub %d" % f)
            dump = os.path.join(DIR, "_dump.txt")
            d = call("dumpverts " + dump)
            rows = [tuple(map(float, ln.split())) for ln in open(dump) if ln.strip()]
            pts = [r[:3] for r in rows]
            if key == "simple.abc":
                normal_errs.append(normal_check(rows))
            errs.append(compare(pts, t["maya"][f]))
            errs_abc.append(compare(pts, t["pyalembic"][f]))
        ok = bool(o["ok"]) and o["frames"] == frames and max(errs) <= TOL and info["format"] == "Alembic (Ogawa)"
        ok = ok and sum(normal_errs) == 0
        ok_all = ok_all and ok
        case = {"file": path, "truth": key, "ok": ok, "format": info["format"], "warning": info["warning"],
                "animFrames": o["frames"], "expectedFrames": frames, "triangles": o["triangles"],
                "renderVerts": info["verts"], "mayaVerts": len(t["maya"][0]),
                "maxErrVsMaya": max(errs), "maxErrVsPyAlembic": max(errs_abc),
                "worstFrame": errs.index(max(errs)), "badNormals": sum(normal_errs), "boundsMin": info["boundsMin"], "boundsMax": info["boundsMax"]}
        report["cases"].append(case)
        print(json.dumps(case))
        call("scrub 0")
        call("grab " + os.path.join(DIR, os.path.splitext(os.path.basename(path))[0] + "_f1.png"))
        call("scrub %d" % (frames - 1))
        call("grab " + os.path.join(DIR, os.path.splitext(os.path.basename(path))[0] + "_f%d.png" % frames))
    call("quit")
    try:
        p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        p.kill()
    report["ok"] = ok_all
    json.dump(report, open(os.path.join(DIR, "abc_verify_report.json"), "w"), indent=1)
    print("ALL OK" if ok_all else "FAILED")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
