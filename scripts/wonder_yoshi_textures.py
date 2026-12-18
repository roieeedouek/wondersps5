#!/usr/bin/env python3
"""Writes gpu/vk/yoshi_textures.h: how the renderer knows the Yoshi textures it may recolour (gpu/vk/yoshi_colour.h).

For each one, the XXH64 of its top level's bytes as the game holds them (tiled ASTC blocks), its size, whose colour it is
and what kind of picture. Hashes only: no game data is in the header or the repository. Run by a developer when the
supported game version changes:

    python scripts/wonder_yoshi_textures.py --game <dump with romfs and dlc or dlc/romfs>

Needs the zstandard package.
"""

import argparse
import glob
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VARIANTS = ("Green", "Red", "Yellow", "Blue")
KINDS = ("Skin", "Board", "Standee", "Portrait", "Icon", "Glow", "Emblem", "Face", "Plain")   # yoshi_colour::Kind's order
BLOCKS = {0x2D: (4, 4), 0x2E: (5, 4), 0x2F: (5, 5), 0x30: (6, 5), 0x31: (6, 6), 0x32: (8, 5), 0x33: (8, 6), 0x34: (8, 8)}

M = (1 << 64) - 1
P1, P2, P3, P4, P5 = (0x9E3779B185EBCA87, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9, 0x85EBCA77C2B2AE63, 0x27D4EB2F165667C5)


def _rotl(x, r):
    return ((x << r) | (x >> (64 - r))) & M


def _round(acc, lane):
    return (_rotl((acc + lane * P2) & M, 31) * P1) & M


def xxh64(data, seed=0):
    n, i = len(data), 0
    if n >= 32:
        v = [(seed + P1 + P2) & M, (seed + P2) & M, seed & M, (seed - P1) & M]
        stripes = n // 32
        lanes = struct.unpack_from("<%dQ" % (stripes * 4), data)
        for k in range(4):
            a = v[k]
            for lane in lanes[k::4]:
                a = _round(a, lane)
            v[k] = a
        i = stripes * 32
        h = (_rotl(v[0], 1) + _rotl(v[1], 7) + _rotl(v[2], 12) + _rotl(v[3], 18)) & M
        for a in v:
            h = ((h ^ _round(0, a)) * P1 + P4) & M
    else:
        h = (seed + P5) & M
    h = (h + n) & M
    while i + 8 <= n:
        h = (_rotl(h ^ _round(0, struct.unpack_from("<Q", data, i)[0]), 27) * P1 + P4) & M
        i += 8
    if i + 4 <= n:
        h = (_rotl(h ^ (struct.unpack_from("<I", data, i)[0] * P1) & M, 23) * P2 + P3) & M
        i += 4
    while i < n:
        h = (_rotl(h ^ (data[i] * P5) & M, 11) * P1) & M
        i += 1
    h ^= h >> 33
    h = (h * P2) & M
    h ^= h >> 29
    h = (h * P3) & M
    return h ^ (h >> 32)


def unzstd(data):
    import zstandard
    return zstandard.ZstdDecompressor().decompress(data, max_output_size=1 << 29)


def sarc(data):
    head = struct.unpack_from("<H", data, 4)[0]
    start = struct.unpack_from("<I", data, 12)[0]
    count = struct.unpack_from("<H", data, head + 6)[0]
    nodes = head + 12
    names = nodes + count * 16 + 8
    for i in range(count):
        _, attr, a, b = struct.unpack_from("<4I", data, nodes + i * 16)
        at = names + (attr & 0xFFFFFF) * 4
        yield data[at:data.index(b"\0", at)].decode(), data[start + a:start + b]


def textures(data):
    """(name, width, height, format, top level's bytes) of every texture in the BNTX inside `data`"""
    at = data.find(b"BRTI")
    while at >= 0:
        base = data.rfind(b"BNTX\0\0\0\0", 0, at)
        fmt = struct.unpack_from("<I", data, at + 28)[0]
        width, height = struct.unpack_from("<ii", data, at + 36)
        log2_gobs = struct.unpack_from("<I", data, at + 52)[0] & 7
        size = struct.unpack_from("<I", data, at + 80)[0]
        name_at = base + struct.unpack_from("<Q", data, at + 96)[0]
        pointers = base + struct.unpack_from("<Q", data, at + 112)[0]
        length = struct.unpack_from("<H", data, name_at)[0]
        name = data[name_at + 2:name_at + 2 + length].decode("latin1")
        if fmt >> 8 in BLOCKS:
            bw, bh = BLOCKS[fmt >> 8]
            across, down = (width + bw - 1) // bw, (height + bh - 1) // bh
            while log2_gobs and (8 << log2_gobs) // 2 >= down:
                log2_gobs -= 1
            gobs = (across * 16 + 63) // 64
            rows = (down + (8 << log2_gobs) - 1) >> (3 + log2_gobs)
            top = gobs * rows * (512 << log2_gobs)
            start = base + struct.unpack_from("<Q", data, pointers)[0]
            pixels = data[start:start + min(top, size)]
            yield name, width, height, fmt, pixels + bytes(top - len(pixels))
        at = data.find(b"BRTI", at + 4)


def model(name):
    """(variant, kind) of a model's texture, or None"""
    # PlayerJumpUni[Super]Anm's YoshiGreen/Red/Yellow/Blue texture
    # animations bind body 7/8/9/10, respectively. Neither the spike nor
    # eye textures should change (some are shared by several players).
    found = re.fullmatch(r"JumpUni(?:Super)?BodyMat_Alb\.(7|8|9|10)", name)
    if found:
        return int(found[1]) - 7, "Skin"
    found = re.fullmatch(r"Yoshi\w*?(Body|Face|Eyelid|Parachute|Egg)Mat_Alb\.(\d+)", name)
    if found:
        return int(found[2]) % 4, "Face" if found[1] == "Face" else "Skin"
    found = re.fullmatch(r"Yoshi(Green|Red|Yellow|Blue)\d\d_BoardMat_Alb", name)
    if found:
        return VARIANTS.index(found[1]), "Board"
    for prefix, order in (("FlagMiddleSymbolMat_Alb.", (8, 9, 10, 11)), ("GoalFlagMat_Alb.", (9, 10, 11, 12)),
                          ("BlockCharaBMat_Alb.", (8, 9, 11, 10))):
        if name.startswith(prefix) and name[len(prefix):].isdigit() and int(name[len(prefix):]) in order:
            return order.index(int(name[len(prefix):])), "Emblem"
    return None


def picture(name):
    """(variant, kind) of a UI picture, or None"""
    name = name.split("^")[0]
    found = re.fullmatch(r"(CharaImg|CharaImgBridge|IconPlayer|IconPlayerBridge|IconDummyKakashi|Kakashi)Yoshi"
                         r"(Green|Red|Yellow|Blue)(\d\d)?", name)
    if not found:
        return None
    what, variant, number = found[1], VARIANTS.index(found[2]), found[3]
    if what == "CharaImg":
        return variant, "Portrait"
    if what == "Kakashi":
        return variant, "Plain" if number in ("10", "11") else "Standee"
    return variant, "Glow" if what == "IconDummyKakashi" and number == "01" else "Icon"


def collect(romfs):
    # Generic transformation resources can contain Yoshi-specific, variant-indexed albedo
    # textures. model() still rejects shared surfaces, eyes, and material maps.
    models = ("PlayerYoshi*", "PlayerBall*", "PlayerRubberBall*", "PlayerKuribo*", "PlayerBlockSink*",
              "PlayerJumpUni*", "PlayerSlimeBody*", "KakashiTexYoshi*", "ObjectFlagMiddle",
              "ObjectGoalFlag", "ObjectBlockChara")
    for pattern in models:
        for path in glob.glob(os.path.join(romfs, "Model", pattern + ".bfres.zs")):
            with open(path, "rb") as f:
                yield model, unzstd(f.read())
    for pattern in ("Icon/Icon*Yoshi*", "Kakashi/KakashiYoshi*"):
        for path in glob.glob(os.path.join(romfs, "UI", "Tex", pattern + ".bntx.zs")):
            with open(path, "rb") as f:
                yield picture, unzstd(f.read())
    for path in glob.glob(os.path.join(romfs, "Layout", "*.Nin_Ounce_NVN2.blarc.zs")):
        with open(path, "rb") as f:
            for name, member in sarc(unzstd(f.read())):
                if name.endswith(".bntx"):
                    yield picture, member


def romfs_roots(game):
    """Base game and the two extracted DLC layouts supported by the Builder."""
    for sub in ("romfs", os.path.join("dlc", "romfs"), "dlc"):
        root = os.path.join(game, sub)
        if os.path.isdir(os.path.join(root, "Model")):
            yield root


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--game", required=True, help="the dump's folder (romfs and optionally dlc or dlc/romfs)")
    ap.add_argument("--out", default=os.path.join(ROOT, "gpu", "vk", "yoshi_textures.h"))
    a = ap.parse_args()
    found = {}   # (hash, width, height) -> (variant, kind, name)
    for romfs in romfs_roots(a.game):
        for classify, data in collect(romfs):
            for name, width, height, _, pixels in textures(data):
                what = classify(name)
                if not what:
                    continue
                key = xxh64(pixels), width, height
                if key in found and found[key][0] != what[0]:
                    sys.exit("%s and %s are the same picture for two Yoshis" % (name, found[key][2]))
                found.setdefault(key, (*what, name))
    if not found:
        sys.exit("no Yoshi textures under " + a.game)
    lines = ["// Made by scripts/wonder_yoshi_textures.py from the supported game: XXH64 of each Yoshi texture's top level as",
             "// the game holds it, its size, whose colour it is and its kind (yoshi_colour.h). Hashes only, no game data.",
             "#pragma once", "#include \"yoshi_colour.h\"", "", "namespace yoshi_colour {", "",
             "struct Texel { uint64_t hash; uint16_t width, height; uint8_t variant; Kind kind; };",
             "inline constexpr Texel kTextures[] = {   // (sorted by hash)"]
    for (h, width, height), (variant, kind, name) in sorted(found.items()):
        lines.append("    {0x%016xull, %d, %d, %d, %s},   // %s" % (h, width, height, variant, kind, name.split("^")[0]))
    sizes = sorted({(width, height) for _, width, height in found})
    lines += ["};", "", "/// Any Yoshi texture this size? (before a texture's bytes are hashed)",
              "inline bool size_known(uint32_t w, uint32_t h) {", "    return %s;" % " || ".join(
                  "(w == %d && h == %d)" % s for s in sizes), "}",
              "/// Its place in kTextures, -1 none",
              "inline int find(uint64_t hash, uint32_t w, uint32_t h) {",
              "    const Texel* end = kTextures + sizeof kTextures / sizeof kTextures[0];",
              "    const Texel* t = std::lower_bound(kTextures, end, hash, [](const Texel& a, uint64_t v) { return a.hash < v; });",
              "    return t != end && t->hash == hash && t->width == w && t->height == h ? (int)(t - kTextures) : -1;",
              "}", "", "} // namespace yoshi_colour", ""]
    with open(a.out, "w", newline="\n") as f:
        f.write("\n".join(lines))
    print("%d textures -> %s" % (len(found), a.out))
    for v, label in enumerate(VARIANTS):
        mine = [k for (variant, k, _) in found.values() if variant == v]
        print("  %-6s %s" % (label, ", ".join("%s %d" % (k, mine.count(k)) for k in KINDS if k in mine)))


if __name__ == "__main__":
    main()
