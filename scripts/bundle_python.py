"""Stage the Python runtime that CHARONOS.exe embeds for plugins.

Run with the SAME interpreter CHARONOS was built against (scripts/package.ps1 reads it from
CMakeCache.txt), so the runtime matches the python3XY.dll the executable imports:

    python bundle_python.py <stage dir>

Layout written into <stage dir>:
    python3XY.dll           next to CHARONOS.exe (imported at start-up, so it must be there)
    python/python3XY.zip    precompiled standard library (no tests, IDLE, tkinter, pip, site-packages)
    python/*.pyd, *.dll     extension modules and their DLLs (OpenSSL, libffi, sqlite, zlib, ...)
    licenses/Python-LICENSE.txt

PythonPluginRuntime starts the interpreter in isolated mode with home = <exe dir>/python, so users
do not need Python installed and a system Python cannot interfere.
"""
import py_compile
import shutil
import sys
import tempfile
import zipfile
from pathlib import Path

# Standard-library parts a plugin host does not need (and that would bloat the installer).
SKIP_LIB = {
    "site-packages", "test", "idlelib", "tkinter", "turtledemo", "ensurepip", "venv",
    "lib2to3", "pydoc_data", "__pycache__", "__phello__",
}
SKIP_LIB_FILES = {"turtle.py"}
# DLLs-folder files that belong to the skipped parts or to CPython's own test suite.
SKIP_DLL_PREFIXES = ("_test", "_tkinter", "tcl", "tk", "libtommath", "_ctypes_test")


def lib_filter(path: str) -> bool:
    p = Path(path)
    if p.name in SKIP_LIB or p.name in SKIP_LIB_FILES:
        return False
    return not any(part in SKIP_LIB for part in p.parts)


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    stage = Path(sys.argv[1]).resolve()
    base = Path(sys.base_prefix)
    tag = f"{sys.version_info.major}{sys.version_info.minor}"
    dll = base / f"python{tag}.dll"
    if not dll.is_file():
        raise SystemExit(f"{dll} not found; is this the python.org Windows build?")

    out = stage / "python"
    out.mkdir(parents=True, exist_ok=True)
    shutil.copy2(dll, stage / dll.name)

    copied = 0
    for f in sorted((base / "DLLs").iterdir()):
        if f.suffix.lower() not in (".pyd", ".dll"):
            continue
        if f.name.lower().startswith(SKIP_DLL_PREFIXES):
            continue
        shutil.copy2(f, out / f.name)
        copied += 1

    zip_path = out / f"python{tag}.zip"
    lib = base / "Lib"
    skipped = []
    # Compile into a temp folder: py_compile/PyZipFile would otherwise write __pycache__ into the
    # (often read-only) Python install. Unchecked-hash .pyc files need no source next to them.
    with (tempfile.TemporaryDirectory() as tmp,
          zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as z):
        for src in sorted(lib.rglob("*.py")):
            rel = src.relative_to(lib)
            if not lib_filter(str(rel)):
                continue
            pyc = Path(tmp) / rel.with_suffix(".pyc")
            pyc.parent.mkdir(parents=True, exist_ok=True)
            try:
                py_compile.compile(str(src), cfile=str(pyc), dfile=str(rel), doraise=True,
                                   invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH)
            except py_compile.PyCompileError:
                skipped.append(str(rel))
                continue
            z.write(pyc, rel.with_suffix(".pyc").as_posix())
    if skipped:
        print(f"Skipped {len(skipped)} file(s) that do not compile: {', '.join(skipped)}")

    licenses = stage / "licenses"
    licenses.mkdir(exist_ok=True)
    if (base / "LICENSE.txt").is_file():
        shutil.copy2(base / "LICENSE.txt", licenses / "Python-LICENSE.txt")

    size = zip_path.stat().st_size / (1024 * 1024)
    print(f"Bundled Python {sys.version.split()[0]}: {dll.name}, {copied} extension files, "
          f"{zip_path.name} ({size:.1f} MB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
