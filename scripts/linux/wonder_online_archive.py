"""Combine the static CMake outputs for the x86-64 Linux AppImage."""
import argparse
from pathlib import Path
import subprocess


def combine(build, ar):
    archives = []
    for name in ("wonder_online", "datachannel-static", "usrsctp", "juice-static", "mbedtls",
                 "mbedx509", "mbedcrypto", "everest", "p256m"):
        path, = build.rglob(f"lib{name}.a")
        archives.append(path.relative_to(build).as_posix())
    script = "create wondershot-linux.a\n" + "".join(f"addlib {p}\n" for p in archives) + "save\nend\n"
    subprocess.run([ar, "-M"], input=script, text=True, cwd=build, check=True)
    return build / "wondershot-linux.a"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--ar", default="llvm-ar")
    args = parser.parse_args()
    print(combine(args.build, args.ar))
