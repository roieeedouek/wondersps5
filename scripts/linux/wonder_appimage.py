"""Pack Wondershot from audited source paths and Linux dependencies. See builder/linux/Wondershot.md."""
import argparse
import hashlib
import io
from pathlib import Path
import stat
import subprocess
import tarfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
T = "usr/share/longshot/"
RUNTIME = "617aa77314d57c8b8e4fae9c3f0b35af7b30d5529cb69e98f64f92510ed98a46"
PYTHON = "ce4f6d0a6cfdb3bed6e44c2f9affd85943c76a42e25ad3a259002f31d6fb8a20"
QT = {
    "pyside6_essentials-6.10.2-cp39-abi3-manylinux_2_34_x86_64.whl": "660aea45bfa36f1e06f799b934c2a7df963bd31abc5083e8bb8a5bfaef45686b",
    "shiboken6-6.10.2-cp39-abi3-manylinux_2_34_x86_64.whl": "ace0790032d9cb0adda644b94ee28d59410180d9773643bb6cf8438c361987ad",
}


def gui_file(name):
    if not name.startswith("PySide6/"):
        return True
    if name.startswith("PySide6/Qt/lib/"):
        return Path(name).name.startswith(("libicu", "libQt6Core.", "libQt6Gui.", "libQt6Widgets.", "libQt6DBus.",
                                           "libQt6XcbQpa.", "libQt6WaylandClient.", "libQt6OpenGL.", "libQt6Network."))
    return name.startswith(("PySide6/Qt/plugins/platforms/", "PySide6/Qt/plugins/wayland",
                            "PySide6/Qt/plugins/xcbglintegrations/", "PySide6/Qt/plugins/imageformats/",
                            "PySide6/QtCore.", "PySide6/QtGui.", "PySide6/QtWidgets.", "PySide6/libpyside6.",
                            "PySide6/__init__.", "PySide6/_config.", "PySide6/_git_pyside_version."))


def verify(path, digest):
    with path.open("rb") as f:
        if hashlib.file_digest(f, "sha256").hexdigest() != digest:
            raise ValueError(f"Checksum mismatch for {path.name}")


def pack_renhdrum(put, deps):
    # The Builder must bring the matching Linux library; its customers do not install Rust.
    import sys
    sys.path.insert(0, str(ROOT / "scripts"))
    try:
        from renhdrum import problems
    finally:
        sys.path.pop(0)
    library = (deps / "renhdrum.so").read_bytes()
    bad = problems(library, "linux")
    if bad:
        raise ValueError("renhdrum.so: " + "; ".join(bad))
    put(T + "third_party/renhdrum/renhdrum.so", library, 0o755)


def pack(tar, deps, version):
    def put(name, data, mode=0o644, link=None):
        item = tarfile.TarInfo(name)
        item.mode = mode
        if link:
            item.type = tarfile.SYMTYPE
            item.linkname = link
        else:
            item.size = len(data)
        tar.addfile(item, io.BytesIO(data))

    put("AppRun", (ROOT / "builder/linux/Wondershot.AppRun").read_bytes(), 0o755)
    put("recomplauncher.json", (ROOT / "recomplauncher.json").read_bytes())
    for package, src, dst, sha in (
        ("glslang-tools", "glslangValidator", "glslang", "cf71ac44d16516e311ccfb9796757d6d11d7a59d4a733aa27214bef4cef381ad"),
        ("spirv-cross", "spirv-cross", "spirv-cross", "e04286e2d4965aeaed0b6cf8d842e8cb98f536d5a1f2deb1b6aa5c76f1801a68"),
    ):
        binary = deps / "debtools/usr/bin" / src
        verify(binary, sha)
        put(T + "shader-tools/" + dst, binary.read_bytes(), 0o755)
        put(T + "shader-tools/" + dst + ".copyright", (deps / "debtools/usr/share/doc" / package / "copyright").read_bytes())
    put(T + "host/wonder_online/libwonder_online.a", (deps / "netbuild/wondershot-linux.a").read_bytes())
    for name in ("selawk.ttf", "selawksb.ttf", "selawik-license.txt",
                 "BarlowSemiCondensed-SemiBold.ttf", "barlow-license.txt"):
        path = "builder/linux/fonts/" + name
        put(T + path, (ROOT / path).read_bytes())
    put("wondershot.desktop", b"[Desktop Entry]\nType=Application\nName=Wondershot Builder\nExec=AppRun\nIcon=wondershot\nCategories=Game;\nTerminal=false\n")
    from PIL import Image
    icon = io.BytesIO()
    Image.open(ROOT / "builder/setup/wonder.ico").save(icon, format="PNG")
    put("wondershot.png", icon.getvalue())
    put(".DirIcon", b"", 0o777, "wondershot.png")
    put(T + "VERSION", (version + "\n").encode())
    put(T + "version.txt", (version + "\n").encode())
    pack_renhdrum(put, deps)
    paths = subprocess.check_output(["git", "ls-files", "-z", "--", "nx2", "gpu", "host", "third_party",
                                     "assets/profiles", "scripts", "tools.lock", "LICENSE", "README.md",
                                     "requirements.txt", "builder/linux/linux_tools.py"], cwd=ROOT).decode().split("\0")
    art = {"builder/art/" + name for name in ("game.png", "tools.png", "build.png", "play.png", "runner.png", "castle.png", "victory-flag.png")}
    for p in sorted(set(paths) | art | {"builder/linux/wondershot.py", "builder/linux/wonder_gui.py",
                                       "builder/linux/wonder_home.py", "builder/setup/wonder.bmp",
                                       "host/wonder_online/linux_http.inc", "scripts/linux/wonder_online_archive.py"}):
        if not p or p.startswith(("third_party/sdl2/", "scripts/linux/wonder_appimage.py")):
            continue
        if p.endswith((".dll", ".exe", ".so", ".pyc")):
            continue
        if p.endswith((".sav", ".nup", ".spv", ".keys", ".log", "image.bin", "wonder_options.ini", "language.txt")):
            raise ValueError(p)
        put(T + p, (ROOT / p).read_bytes())
    lift = "third_party/a64-kit/lift/"
    stamp = hashlib.sha1(b"".join((ROOT / lift / p).read_bytes() for p in ("a64emit.cpp", "suyu/arm64_to_c.h")))
    put(T + lift + "liba64emit.so.sha1", stamp.hexdigest().encode())
    put(T + lift + "liba64emit.so", (deps / "liba64emit.so").read_bytes(), 0o755)
    put(T + "third_party/zbic/zbic.so", (deps / "zbic.so").read_bytes(), 0o755)
    with tarfile.open(deps / "python.tar.gz") as py:
        for member in py:
            if member.isdir() or any(x in member.name for x in ("/test/", "/__pycache__/", "/idlelib/", "/ensurepip/", "/site-packages/pip")):
                continue
            if member.isfile() or member.issym():
                put("usr/" + member.name, py.extractfile(member).read() if member.isfile() else b"",
                    member.mode, member.linkname if member.issym() else None)
    for wheel, digest in QT.items():
        verify(deps / "qt-linux" / wheel, digest)
    for wheel in [*sorted((deps / "pinned").glob("*.whl")), *(deps / "qt-linux" / name for name in QT)]:
        with zipfile.ZipFile(wheel) as z:
            for m in z.infolist():
                if not m.is_dir() and gui_file(m.filename):
                    put("usr/python/lib/python3.12/site-packages/" + m.filename, z.read(m))
    for line in (ROOT / "tools.lock").read_text().splitlines():
        if not line.startswith("tool ") or " linux-x64 " not in line:
            continue
        _, name, _, _, digest, _, dest, prefix, *_ = line.split()
        archive = deps / (name + ".zip")
        verify(archive, digest)
        with zipfile.ZipFile(archive) as z:
            for m in z.infolist():
                if not m.is_dir() and m.filename.startswith(prefix + "/"):
                    mode = m.external_attr >> 16
                    data = z.read(m)
                    put(dest + m.filename[len(prefix):], data, mode & 0o777, data.decode() if stat.S_ISLNK(mode) else None)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("deps", type=Path)
    ap.add_argument("output", type=Path)
    ap.add_argument("--version", default="dev")
    ap.add_argument("--zip", type=Path, help="Also package the AppImage as a Linux release ZIP")
    a = ap.parse_args()
    verify(a.deps / "runtime", RUNTIME)
    verify(a.deps / "python.tar.gz", PYTHON)
    with (a.deps / "payload.tar").open("w+b") as stream:
        with tarfile.open(fileobj=stream, mode="w", format=tarfile.GNU_FORMAT) as tar:
            pack(tar, a.deps, a.version)
        stream.seek(0)
        subprocess.run(["mksquashfs", "-", "payload.squashfs", "-tar", "-noappend", "-all-root",
                        "-comp", "zstd", "-Xcompression-level", "6", "-processors", "4", "-no-progress"],
                       cwd=a.deps, stdin=stream, check=True)
    with a.output.open("wb") as f:
        for name in ("runtime", "payload.squashfs"):
            f.write((a.deps / name).read_bytes())
    a.output.chmod(0o755)
    if a.zip:
        with zipfile.ZipFile(a.zip, "w") as release:
            release.write(a.output, a.output.name)
            release.write(ROOT / "builder/linux/Wondershot.md", "README.md")
            release.write(ROOT / "recomplauncher.json", "recomplauncher.json")


if __name__ == "__main__":
    main()
