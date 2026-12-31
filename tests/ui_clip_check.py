"""Item #23: finds button / combo-box labels that don't fit (clipped on both sides) in the real
CHARONOS GUI, in every UI language, in the main window and in the main dialogs.

python tests/ui_clip_check.py <build_dir> <out_dir> [--sizes 1280x800,1024x700]
Writes <out_dir>/ui_clip_report.json and a screenshot per language/dialog.
"""

import json
import os
import subprocess
import sys
import time

BUILD = os.path.abspath(sys.argv[1])
OUT = os.path.abspath(sys.argv[2])
os.makedirs(OUT, exist_ok=True)
LANGS = ["en", "ko", "ja", "zh"]
# Dialog-opening actions, by objectName (stable across languages) or by "#index" in the action list.
DIALOGS = [
    ("settings", "command/Ctrl+,"),
    ("new_project", "command/Ctrl+N"),
    ("export", "command/Ctrl+E"),
    ("export_frame", "command/Ctrl+Shift+E"),
    ("plugins", "command/Plugins"),
    ("downloader", "command/command-4"),
    ("timeline_settings", "command/command-80"),
    ("filter_settings", "command/Ctrl+Alt+F"),
    ("updates", "CheckForUpdates"),
]


def harness(lang):
    env = dict(os.environ)
    env["PATH"] = r"C:\Qt\6.10.3\msvc2022_64\bin;C:\dev\ffmpeg\bin;" + env["PATH"]
    env["HARNESS_LANG"] = lang
    p = subprocess.Popen([os.path.join(BUILD, "live_sync_gui_harness.exe")], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, text=True, encoding="utf-8", env=env, cwd=BUILD)

    def call(cmd, want=None):
        if cmd:
            p.stdin.write(cmd + "\n")
            p.stdin.flush()
        want = want or (cmd.split()[0] if cmd else "ready")
        while True:
            line = p.stdout.readline()
            if not line:
                raise RuntimeError("harness exited")
            if line.startswith("R "):
                r = json.loads(line[2:])
                if r.get("cmd") == want:
                    return r

    call("")
    return p, call


def main():
    report = {"languages": {}}
    total = 0
    for lang in LANGS:
        p, call = harness(lang)
        res = {}
        r = call("clipcheck")
        call("shot " + os.path.join(OUT, "%s_main.png" % lang))
        res["main"] = r
        for name, action in DIALOGS:
            t = call("trigger " + action)
            if not t.get("ok"):
                res[name] = {"error": "action not found"}
                continue
            time.sleep(1.2)
            r = call("clipcheck")
            res[name] = r
            call("shotmodal " + os.path.join(OUT, "%s_%s.png" % (lang, name)))
            # paged dialogs (Settings): visit every page
            nav = call("click SettingsNav 0")
            for i in range(1, nav.get("count", 0) if nav.get("ok") else 0):
                call("click SettingsNav %d" % i)
                rp = call("clipcheck")
                res["%s_page%d" % (name, i)] = rp
                call("shotmodal " + os.path.join(OUT, "%s_%s_page%d.png" % (lang, name, i)))
            c = call("closemodal")
            if not c.get("ok"):  # non-modal (dock / tool window): leave it, it is checked again later
                res[name]["modal"] = False
            time.sleep(0.4)
        try:
            call("quit")
        except RuntimeError:
            pass
        try:
            p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p.kill()
        # de-duplicate (the main window is re-scanned under every dialog)
        seen = {}
        for where, r in res.items():
            for c in r.get("clipped", []):
                key = (c["window"], c["name"], c["class"], c["text"])
                seen.setdefault(key, dict(c, where=where))
        report["languages"][lang] = {"checked": {k: v.get("checked") for k, v in res.items()},
                                     "clipped": list(seen.values())}
        total += len(seen)
        print(lang, "clipped:", len(seen))
        for c in seen.values():
            print("   %-28s %-26s %-14s %-40r textW %4d room %4d (w %d)" % (
                c["window"][:28], c["name"][:26], c["class"][:14], c["text"][:40], c["textW"], c["room"], c["w"]))
    report["totalClipped"] = total
    json.dump(report, open(os.path.join(OUT, "ui_clip_report.json"), "w", encoding="utf-8"), ensure_ascii=False, indent=1)
    print("TOTAL", total)
    return 0 if total == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
