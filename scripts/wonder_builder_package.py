"""The Wondershot Builder's folder and zip: the app (builder/WondershotBuilder) with the sources its build reads under tools\\ and the
Python that runs them. No game data is involved. Python's standard library only.

    python -I scripts/wonder_builder_package.py <out folder> --publish <dotnet publish folder> [--zip <file>] [--version <x.y.z>] [--renhdrum <dll>]

The publish folder is `dotnet publish builder/WondershotBuilder -c Release` (self-contained: the player installs nothing). The folder
made is WondershotBuilder.exe, its files, and tools\\ with the gpu, host, nx2, scripts, third_party and assets the build needs,
tools.lock, tools\\python and the compiler and libraries needed for an offline Windows x64 build.
"""
import argparse
import os
import shutil
import sys
import zipfile

sys.dont_write_bytecode = True   # (the build's own modules are imported from the package: no __pycache__ in it)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (python -I leaves the script's folder off the path)
import tools  # noqa: E402
from helpers import ROOT  # noqa: E402

# (what the player's build reads, as in a checkout: nx2/build.py and nx2/lift.py reach gpu, host, third_party and assets by their
# place beside nx2; builder/setup/wonder.ico is the exe's icon)
SOURCES = ("gpu", "host", "nx2", "scripts", "third_party", "assets/profiles", "assets/pipeline_states", "builder/setup")
FILES = ("tools.lock", "requirements.txt", "LICENSE", "README.md")
SKIP_DIRS = {"__pycache__", ".git", "target", "work", "build", "tests", ".venv", "node_modules"}
SKIP_SUFFIX = (".pyc", ".pyo", ".obj", ".o", ".pdb", ".ilk", ".exe", ".dll", ".so")
# (built on the player's PC by third_party/a64-kit/lift/build_emit.py the first time the lift runs: a checkout's copy stays out)
SKIP_NAMES = {"a64emit.dll", "a64emit.dll.sha1"}
# Alpha.44's updater refuses packages expanding beyond this size. Keep new releases compatible with it.
LEGACY_EXPANDED_LIMIT = 2 * (600 << 20)
LEGACY_ZIP_LIMIT = 600 << 20
UNUSED_MINGW_TARGETS = ("aarch64-w64-mingw32", "armv7-w64-mingw32", "i686-w64-mingw32")


def copy_tree(src, dst):
    count = 0
    for d, dirs, names in os.walk(src):
        dirs[:] = [x for x in dirs if x not in SKIP_DIRS]
        rel = os.path.relpath(d, src)
        for n in names:
            if n.endswith(SKIP_SUFFIX) or n in SKIP_NAMES:
                continue
            target = os.path.join(dst, rel, n) if rel != "." else os.path.join(dst, n)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            shutil.copyfile(os.path.join(d, n), target)
            count += 1
    return count


def package(a):
    out = os.path.abspath(a.out)
    if os.path.exists(out):
        shutil.rmtree(out)
    shutil.copytree(a.publish, out)
    shutil.copyfile(os.path.join(ROOT, "recomplauncher.json"), os.path.join(out, "recomplauncher.json"))
    dest = os.path.join(out, "tools")
    total = 0
    for rel in SOURCES:
        src = os.path.join(ROOT, *rel.split("/"))
        if not os.path.isdir(src):
            print("error: %s is not in this checkout" % rel, file=sys.stderr)
            return 1
        total += copy_tree(src, os.path.join(dest, *rel.split("/")))
    for f in FILES:
        if os.path.isfile(os.path.join(ROOT, f)):
            shutil.copyfile(os.path.join(ROOT, f), os.path.join(dest, f))
    # (the Python that runs the build: tools.lock's, its size and SHA-256 checked)
    stage = os.path.join(out, ".stage")
    os.makedirs(stage)
    tools.install(stage, [tools.named(tools.load(), "python")])
    shutil.move(os.path.join(stage, "LongshotBuilder", "tools", "python"), os.path.join(dest, "python"))
    # (the rest of tools.lock's windows tools, where nx2/make_wonder.py's ensure_tools looks: its dest after "/tools/")
    rest = [t for t in tools.of_system(tools.load(), "windows-x64") if t.name != "python"]
    tools.install(stage, rest)
    for t in rest:
        src = os.path.join(stage, *t.dest.split("/"))
        target = os.path.join(dest, *t.dest.split("/tools/", 1)[-1].split("/"))
        if os.path.isdir(target):   # (third_party: the tracked sources are there already, the prebuilt files merge into them)
            shutil.copytree(src, target, dirs_exist_ok=True)
        else:
            shutil.move(src, target)
    shutil.rmtree(stage)
    bundle_shader_tools(dest)
    bundle_online_tools(dest)
    trim_mingw(dest)
    remove_build_artifacts(dest)
    dll = getattr(a, "renhdrum", None)
    if dll:   # (scripts/renhdrum.py build: where nx2/make_wonder.py's assemble looks, so the player's game folder gets it)
        import renhdrum
        with open(dll, "rb") as f:
            bad = renhdrum.problems(f.read(), "windows")   # (a Linux library under the name: a "Bad Image" box on Windows)
        if bad:
            print("error: %s: %s" % (dll, "; ".join(bad)), file=sys.stderr)
            return 1
        os.makedirs(os.path.join(dest, "third_party", "renhdrum"), exist_ok=True)
        shutil.copyfile(dll, os.path.join(dest, "third_party", "renhdrum", "renhdrum.dll"))
    for stamp in (os.path.join(dest, "version.txt"), os.path.join(out, "builder_version.txt")):
        with open(stamp, "w", encoding="utf-8", newline="\n") as f:
            f.write((a.version or "dev") + "\n")
    print("package folder: %s (%d source files)" % (out, total))
    if a.zip:
        make_zip(out, a.zip)
    return 0


def bundle_shader_tools(dest):
    """tools/shader-tools with glslang.exe and spirv-cross.exe, made by the build's own step (ensure_shader_tools: glslang's
    release, SPIRV-Cross compiled with the llvm-mingw already in dest), so the HDR step fetches nothing on a player's PC"""
    sys.path.insert(0, os.path.join(dest, "nx2"))
    import make_wonder
    make_wonder.ensure_shader_tools(dest)


def bundle_online_tools(dest):
    """tools/online-tools: the pinned CMake and Ninja archives (SHA-256 and size checked) nx2/wonder_online.py takes first"""
    sys.path.insert(0, os.path.join(dest, "nx2"))
    import wonder_online
    folder = os.path.join(dest, "online-tools")
    os.makedirs(folder, exist_ok=True)
    for spec in wonder_online.TOOLS:
        wonder_online.archive_of(wonder_online.Path(folder), spec)   # (downloaded and checked into the folder under its own name)


def trim_mingw(dest):
    """The Windows builder targets x86-64; other target sysroots are not used by its compiler."""
    for target in UNUSED_MINGW_TARGETS:
        shutil.rmtree(os.path.join(dest, "llvm-mingw", target))


def remove_build_artifacts(dest):
    """The emitter is built locally, and CPM's sample shaders are not needed by the build."""
    emitter = os.path.join(dest, "third_party", "a64-kit", "lift")
    for name in ("a64emit.dll", "a64emit.dll.sha1", "a64emit.lib"):
        path = os.path.join(emitter, name)
        if os.path.isfile(path):
            os.remove(path)
    for folder, _, files in os.walk(os.path.join(dest, "cpm")):
        for name in files:
            if name.lower().endswith(".spv"):
                os.remove(os.path.join(folder, name))


def make_zip(folder, path):
    root = os.path.basename(folder.rstrip("\\/"))
    size = sum(os.path.getsize(os.path.join(d, n)) for d, _, names in os.walk(folder) for n in names)
    if size > LEGACY_EXPANDED_LIMIT:
        raise ValueError("Builder package expands to %d bytes; alpha.44's updater permits at most %d" %
                         (size, LEGACY_EXPANDED_LIMIT))
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for d, _, names in os.walk(folder):
            for n in sorted(names):
                full = os.path.join(d, n)
                z.write(full, os.path.join(root, os.path.relpath(full, folder)))
    if os.path.getsize(path) > LEGACY_ZIP_LIMIT:
        os.remove(path)
        raise ValueError("Builder ZIP exceeds alpha.44's download size limit of %d bytes" % LEGACY_ZIP_LIMIT)
    print("%s: %d MB" % (path, os.path.getsize(path) >> 20))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("out")
    p.add_argument("--publish", required=True)
    p.add_argument("--zip")
    p.add_argument("--version")
    p.add_argument("--renhdrum", help="renhdrum.dll (scripts/renhdrum.py build): RenHDrum's DualSense haptics, in the package")
    return package(p.parse_args())


if __name__ == "__main__":
    sys.exit(main())
