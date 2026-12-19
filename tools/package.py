"""Build the release zips in dist/, one per platform that has been built.

Windows: dist/human_ai-<version>.zip  (needs native/build: run native/build.bat)
  Hearts of Iron IV (game folder)/version.dll    the mod itself (loaded by the game)
  Hearts of Iron IV (game folder)/HumanAI.exe    settings window (started by version.dll)
  Documents/Paradox Interactive/Hearts of Iron IV/mod/human_ai.mod   optional in-game panel,
  Documents/Paradox Interactive/Hearts of Iron IV/mod/human_ai/...   for players not using the Workshop
  README.md, LICENSE

macOS: dist/human_ai-<version>-mac.zip  (needs native/mac/out: run native/mac/build.sh)
  Human AI/install.sh            installs into the game folder (and "uninstall" removes)
  Human AI/libsteam_api.dylib    the mod itself (loaded by the game in place of Steam's library)
  Human AI/HumanAI.app           optional separate settings window
  Human AI/panel/...             the in-game panel (install.sh puts it in the game folder)
  Human AI/README.md, LICENSE

Both need workshop/ (run tools/gen_panel.py).
usage: python tools/package.py
"""
import os
import re
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GAME = "Hearts of Iron IV (game folder)"
DOCS_MOD = "Documents/Paradox Interactive/Hearts of Iron IV/mod"
WORKSHOP = os.path.join(ROOT, "workshop")


def version():
    with open(os.path.join(ROOT, "native", "src", "hai.h"), encoding="utf-8") as f:
        return re.search(r'#define HAI_VERSION "([^"]+)"', f.read()).group(1)


def add_tree(z, folder, prefix):
    """Add a folder to the zip. zipfile keeps each file's mode, so programs stay executable."""
    for base, _, files in os.walk(folder):
        for name in files:
            full = os.path.join(base, name)
            z.write(full, prefix + os.path.relpath(full, folder).replace(os.sep, "/"))


def windows(ver):
    build = os.path.join(ROOT, "native", "build")
    dll, exe = os.path.join(build, "version.dll"), os.path.join(build, "HumanAI.exe")
    if not (os.path.exists(dll) and os.path.exists(exe)):
        return None
    with open(os.path.join(WORKSHOP, "descriptor.mod"), encoding="utf-8") as f:
        descriptor = f.read().strip()
    out = os.path.join(ROOT, "dist", f"human_ai-{ver}.zip")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.write(dll, f"{GAME}/version.dll")
        z.write(exe, f"{GAME}/HumanAI.exe")
        # The launcher resolves a relative path against the Documents game folder.
        z.writestr(f"{DOCS_MOD}/human_ai.mod", descriptor + '\npath="mod/human_ai"\n')
        add_tree(z, WORKSHOP, f"{DOCS_MOD}/human_ai/")
        z.write(os.path.join(ROOT, "README.md"), "README.md")
        z.write(os.path.join(ROOT, "LICENSE"), "LICENSE")
    return out


def mac(ver):
    build = os.path.join(ROOT, "native", "mac", "out")
    lib, app = os.path.join(build, "libsteam_api.dylib"), os.path.join(build, "HumanAI.app")
    if not (os.path.exists(lib) and os.path.isdir(app)):
        return None
    top = "Human AI/"
    out = os.path.join(ROOT, "dist", f"human_ai-{ver}-mac.zip")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.write(os.path.join(ROOT, "native", "mac", "install.sh"), top + "install.sh")
        z.write(lib, top + "libsteam_api.dylib")
        add_tree(z, app, top + "HumanAI.app/")
        add_tree(z, WORKSHOP, top + "panel/")
        z.write(os.path.join(ROOT, "README.md"), top + "README.md")
        z.write(os.path.join(ROOT, "LICENSE"), top + "LICENSE")
    return out


def main():
    if not os.path.exists(os.path.join(WORKSHOP, "descriptor.mod")):
        raise SystemExit("missing: workshop/descriptor.mod (run tools/gen_panel.py)")
    os.makedirs(os.path.join(ROOT, "dist"), exist_ok=True)
    ver = version()
    made = [p for p in (windows(ver), mac(ver)) if p]
    if not made:
        raise SystemExit("nothing built: run native/build.bat (Windows) or native/mac/build.sh (macOS) first")
    for p in made:
        print("wrote", os.path.relpath(p, ROOT))


if __name__ == "__main__":
    main()
