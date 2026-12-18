"""Wonder's UI for screens wider than 16:9, made from the player's own layout files.

Changes to each Switch 2 Edition layout:

- its canvas (the lyt1 size the game builds the UI's projection from) takes the screen's width, so
  nothing is stretched;
- backgrounds, bars, fades and wipes that span the 16:9 canvas are made as wide as the new one;
- a screen capture (wipes, zooms, blurred backdrops) takes the whole canvas and is shown at the same size;
- a scissor that spans the 16:9 canvas (the course card, banners) clips at the new one's edges;
- what sits at a side of the screen gets a parent pane that moves it out to that side. A parent,
  not the pane's own position, because animations write the position.

The pane tables are SuperWonders v1.1.1's (third_party/superwonders; tools/wonder_uw_screen_backgrounds.py and
wonder_uw_map_hud.py, MIT, Copyright (c) 2026 BelmanteGu, https://github.com/vfjoo888/SuperWonders),
with the Switch 2 Edition's renamed and new layouts added. Nothing here holds game data.

    python nx2/wonder_wide_ui.py --game <game folder>     writes <game folder>/wide_ui
"""

import argparse
import fnmatch
import glob
import os
import re
import shutil
import struct
import sys
import zlib

SUFFIX = ".Nin_Ounce_NVN2.blarc.zs"
TABLES = "ResourceSizeTable.*Nin_Ounce_NVN2.rsizetable.zs"
# folder: (the canvas's shape, the shape backgrounds cover). 21:9 screens are 64:27, 43:18 and 12:5:
# the canvas takes the middle one, the backgrounds the widest.
VARIANTS = {"21x9": (43 / 18, 12 / 5), "32x9": (32 / 9, 32 / 9)}
STAMP = "version.txt"
VERSION = "2"

_HF = ("P_Header", "P_ColorLineH01", "P_ColorLineH02", "P_ColorLineH03", "P_Footer")
_RESULT_BARS = tuple("P_ColorLine%s%02d" % (side, i) for side in "HF" for i in range(1, 5)) + \
    tuple("P_ColorBar%s%02d" % (side, i) for side in "HF" for i in range(5))
_HEADER_TITLE = (("T_HeaderTitle", -1), ("T_HeaderTitleSub", -1))
_ZIGZAG = (("P_ZigZagBG", -1),) + _HEADER_TITLE

# layout: panes made wider
WIDEN = {
    "AccountSelect01": ("P_Header", "P_Footer", "P_BG"),
    "BadgeChallengeIntro": ("P_BG",),
    "BadgeSelect01": ("P_PtnBG", "P_ShuffleHeader", "P_ShuffleFooter"),
    "BadgeShop": ("W_ListBG", "P_HeaderEdge", "P_Header", "P_Footer"),
    "Boot": ("P_BG",),
    "CharacterSelect": ("P_BG", "P_CapEasyBG") + _HF,
    "CmnBlurBG": ("P_CapUse01", "P_CapUse"),
    "CmnErrorBlurBG": ("P_CapUse",),
    "CmnOnUIBlurBg": ("P_CapUse", "P_Dot"),
    "ControlGuide": ("P_BG", "P_Header", "P_Footer"),
    "CourseIn": ("P_BG", "P_Ground", "P_PtnJagStatic", "P_PtnJag"),
    "CourseInWindow": ("P_CapUse",),
    "CourseList": ("P_PtnBGCourseList",) + _HF,
    "CourseMiddleDemo": ("P_Header", "P_HeaderFlash", "P_Footer", "P_FooterFlash"),
    "CourseOut": ("P_BG_00",),
    "FadeBlack": ("P_Fade",),
    "FadeBlackDemo": ("P_Fade",),
    "FadeWhite": ("P_Fade",),
    "FadeWhiteDemo": ("P_Fade",),
    "GameOver": ("P_BG", "P_Ground", "P_PtnJagStatic"),
    "GetMotherSeed": ("P_Header", "P_Footer") + _RESULT_BARS,
    "GrandWorldMap": ("P_GrandWorldMap",),
    "KakashiCollection": ("P_TCap",) + _HF,
    "KakashiGet": ("P_CapUse", "P_Dot"),
    "LBadgeSelectHF00": _HF,
    "LBadgeSelectHF01": _HF,
    "LHeaderFooter": ("P_Header", "P_Footer"),
    "MainMenu": ("P_Header", "P_Header_00", "P_Footer", "P_Footer_00", "P_CapUse", "P_Dot",
                 "P_ColorLineH01", "P_ColorLineH02", "P_ColorLineH03"),
    "MemberList": ("P_PtnBGCourseList",) + _HF,
    "MissZanki": ("P_BG",),
    "Option": ("P_BG", "P_Header", "P_Footer"),
    "PlayerNumSelect": ("P_Header", "P_Footer"),
    "QuizStart": ("P_BG",),
    "RaceFinish": ("P_BG", "P_Header", "P_Footer"),
    "RaceFrame": ("P_Header", "P_Footer"),
    "RescueFrame": ("W_Frame",),
    "Result": ("P_Header", "P_Footer") + _RESULT_BARS,
    "TalkFlowerCutIn": ("W_Glow",),
    "Title": (),
    "TitleBlurBG": ("P_CapUse", "P_Mask"),
    "Wipe": ("W_Wipe",),
    "WipeBadgeChallenge": ("W_Wipe",),
    "WipeCourseIn": ("P_CapUse", "W_Wipe"),
    "WipeMiss": ("W_Wipe",),
    "WipeToDown": ("P_Capture", "P_WipeToDown"),
    "WipeToLeft": ("P_Capture", "P_WipeToLeft"),
    "WipeToRight": ("P_Capture", "P_WipeToLeft"),
    "WipeToUp": ("P_Capture", "P_WipeToUp"),
    "WipeWarp": ("P_Capture", "P_WipeToUp"),
    "WipeWonder": ("W_Wipe_00", "W_Wipe_01", "W_Wipe_02"),
    "WorldName": ("P_BG",),
}
# In a layout with no table of its own (the Switch 2 Edition's new screens), a picture or window that
# already spans the canvas and is named as a backdrop is widened too.
BACKDROP = re.compile(r"[PW]_(BG|Bg|Header|Footer|Fade|Wipe|CapUse|CapBGUse|Dot|Garland|ColorBar|"
                      r"ColorLine|Shuffle|PtnBG|EffBG|Blur)")

# layout: panes moved to the left (-1) or right (+1) side
ANCHOR = {
    # the Switch 2 Edition's title: the key art holds the left side, the Bellabel Park panel the right
    "Title": (("P_NormalBG", -1), ("N_Eff", -1), ("P_WonderLogo", -1), ("P_PluseLogo", 1), ("N_Spred", 1),
              ("T_Version", 1), ("L_SwitchBtn", 1)),
    "AccountSelect01": (("N_DeleteSaveData", 1),),
    "AttractionSyncTimer": (("N_Cap", 1),),
    "WorldMapDisplay": (("N_Header01", -1), ("N_Footer01", 1), ("L_Pass", 1)),
    "GameDisplay": (("N_HUD_LT", -1), ("N_BigRandomCoin00", 1)),
    "GameDisplayLift": (("N_OverlapArea", 1),),
    "GameDisplayOverlay": (("N_State", -1), ("N_StateHertPoint", -1)),
    "GameDisplayRace": (("N_OverlapArea", -1),),
    "GameDisplayRank": (("N_OverlapArea", -1),),
    "GameDisplayTagLocal": (("N_HUD_LT", -1),),
    "Pause": (("N_Left", -1), ("N_Right", 1)),
    "FloorNum": (("N_Pos", 1),),
    "MusicTitle": (("W_BG", 1),),
    "NowSaving": (("N_Pos", 1),),
    "NowConnectingCmn": (("N_Pos", -1),),
    "LoadingIcon": (("L_WonderFlowerMorphing", 1),),
    "Wipe": (("L_WonderFlowerMorphing", 1),),
    "Boot": (("L_WonderFlowerMorphing", 1),),
    "CourseOut": (("N_LoadIcon", 1),),
    "Option": (("N_LoadIcon", 1),),
    "LBadgeSelectHF00": _ZIGZAG,
    "LBadgeSelectHF01": _ZIGZAG,
    "LHeaderFooter": _ZIGZAG,
    # (its row of big buttons is laid out by an alignment pane, which centres itself)
    "MainMenu": _HEADER_TITLE + (("L_PlayerCard", 1), ("N_ScreenshotPos", -1)),
    "CharacterSelect": _ZIGZAG,
    "CourseList": _ZIGZAG + (("L_GrandWorldMapBtn", 1),),
    "KakashiCollection": _ZIGZAG,
    # (the card's title ends up where the one over the course is, CourseInCourseName)
    "CourseIn": (("L_BadgeReccomend", -1), ("S_CourseName", -1), ("S_TrainingConditionName", -1)),
    "CourseInCourseName": (("N_Pos", -1),),
    "TalkFlowerCutIn": (("N_Anchor00", 1), ("N_Anchor01", -1), ("N_Anchor02", 1), ("N_Anchor03", -1)),
    "Result": (("N_FlashA", -1), ("N_FlashB", 1)),
    "MemberList": (("P_ZigZagBG", -1), ("T_HeaderTitle", -1), ("T_Title", -1)),
    "MemberListS": (("N_MemberList", -1),),
    "RaceTimer": (("N_All", 1),),
    "StaffCreditsDisplay": (("N_OverlapArea00", -1), ("N_Cap", -1), ("P_CapUse", -1),
                            ("N_OverlapArea01", 1), ("N_BestScore", 1)),
}

PANE_TAGS = (b"pan1", b"pic1", b"prt1", b"wnd1", b"txt1", b"bnd1", b"ali1", b"scr1", b"cpt1")


def decompress(data):
    import zstandard
    return zstandard.ZstdDecompressor().decompress(data, max_output_size=1 << 28)


def compress(data):
    import zstandard
    return zstandard.ZstdCompressor(level=9).compress(data)


def sarc_nodes(d):
    """[(name, node offset, data start, data end)] of a little-endian SARC."""
    if d[:4] != b"SARC" or d[6:8] != b"\xff\xfe":
        raise ValueError("not a little-endian SARC")
    data, count = struct.unpack_from("<I", d, 0xC)[0], struct.unpack_from("<H", d, 0x1A)[0]
    names = 0x20 + count * 0x10 + 8
    out = []
    for i in range(count):
        node = 0x20 + i * 0x10
        _, attr, start, end = struct.unpack_from("<IIII", d, node)
        at = names + (attr & 0xFFFF) * 4
        out.append((d[at:d.index(b"\0", at)].decode(), node, data + start, data + end))
    return out


def sarc_replace(d, files):
    """A file of the same size goes where it was. A grown one goes at the end (0x2000 aligned), so every
    other file keeps its offset and the alignment the game relies on."""
    out = bytearray(d)
    data = struct.unpack_from("<I", d, 0xC)[0]
    for name, node, start, end in sarc_nodes(d):
        if name not in files:
            continue
        new = files[name]
        if len(new) == end - start:
            out[start:end] = new
            continue
        out += b"\0" * (-len(out) % 0x2000)
        at = len(out)
        out += new
        struct.pack_into("<II", out, node + 8, at - data, len(out) - data)
    struct.pack_into("<I", out, 8, len(out))
    return bytes(out)


def sections(d):
    at, count = struct.unpack_from("<H", d, 6)[0], struct.unpack_from("<H", d, 0x10)[0]
    for _ in range(count):
        size = struct.unpack_from("<I", d, at + 4)[0]
        yield at, bytes(d[at:at + 4]), size
        at += size


def pane_name(d, at):
    return bytes(d[at + 0xC:at + 0x24]).split(b"\0")[0].decode("latin1")


def widen_canvas(layout, canvas):
    for at, tag, _ in sections(layout):
        if tag == b"lyt1" and struct.unpack_from("<ff", layout, at + 0xC) == (1920.0, 1080.0):
            struct.pack_into("<f", layout, at + 0xC, canvas)
            return True
    return False


def widen_captures(layout, scale):
    """A screen capture: a plain N_...Cap... pane says what is photographed, a picture of the same size shows it.
    Both take the canvas's width by the same amount, or the picture is stretched. Returns their names."""
    panes = [(at, tag, pane_name(layout, at), struct.unpack_from("<f", layout, at + 0x4C)[0])
             for at, tag, _ in sections(layout) if tag in (b"pan1", b"pic1")]
    wide = [(at, tag, name, width) for at, tag, name, width in panes if "Cap" in name and width >= 1900.0]
    if not any(tag == b"pan1" and name.startswith("N_") for _, tag, name, _ in wide):
        return set()
    for at, _, _, width in wide:
        struct.pack_into("<f", layout, at + 0x4C, width * scale)
    return {name for _, _, name, _ in wide}


def widen_panes(name, layout, factor, missing, done=()):
    wanted = WIDEN.get(name)
    shift = 960.0 * (factor - 1.0)
    found = set()
    for at, tag, _ in sections(layout):
        if tag not in (b"pic1", b"wnd1"):
            continue
        pane = pane_name(layout, at)
        width = struct.unpack_from("<f", layout, at + 0x4C)[0]
        if wanted is None:
            if width < 1900.0 or not BACKDROP.match(pane):
                continue
        elif pane not in wanted:
            continue
        found.add(pane)
        if pane in done:
            continue
        struct.pack_into("<f", layout, at + 0x4C, width * factor)
        # a pane held by its left or right edge moves half the added width, so both sides stay covered
        origin = layout[at + 9] & 3
        if origin and width >= 1900.0:
            x = struct.unpack_from("<f", layout, at + 0x2C)[0]
            struct.pack_into("<f", layout, at + 0x2C, x - shift if origin == 1 else x + shift)
    missing += ["%s/%s" % (name, p) for p in (wanted or ()) if p not in found]


def widen_title(layout, shift, missing):
    """The cream pattern between the title's halves. It tiles, and its wavy edge stays the same distance from
    the pane's middle at any width: moved with the right panel, and wide enough to still reach the left side."""
    found = 0
    for at, tag, _ in sections(layout):
        if tag == b"pic1" and pane_name(layout, at) in ("P_NormalSh", "P_NormalPtn", "P_PtnCompleteSh", "P_PtnComplete"):
            x = struct.unpack_from("<f", layout, at + 0x2C)[0]
            struct.pack_into("<f", layout, at + 0x2C, x + shift)
            struct.pack_into("<f", layout, at + 0x4C, 1920.0 + 4 * shift)
            found += 1
    if found != 4:
        missing.append("Title/pattern")


def in_alignment(layout, table, index):
    """Whether the pane at table[index] is a direct child of an alignment pane, which places its children itself."""
    parents, last = [], b""
    for at, tag, _ in table[:index]:
        if tag == b"pas1":
            parents.append(last)
        elif tag == b"pae1":
            parents.pop()
        elif tag in PANE_TAGS:
            last = tag
    return bool(parents) and parents[-1] == b"ali1"


def children_end(table, i):
    """(the index after the pane at table[i] and its user data, the index after its whole subtree)"""
    j = i + 1
    if j < len(table) and table[j][1] == b"usd1":
        j += 1
    first = j
    if j < len(table) and table[j][1] == b"pas1":
        depth = 0
        while j < len(table):
            depth += {b"pas1": 1, b"pae1": -1}.get(table[j][1], 0)
            j += 1
            if not depth:
                break
    return first, j


def wrap(out, start, end, name, x, scale_x):
    """Puts the sections in out[start:end] under a new pane at (x, 0), scaled across by scale_x."""
    root = next((at, size) for at, tag, size in sections(out) if tag == b"pan1" and pane_name(out, at) == "RootPane")
    parent = bytearray(out[root[0]:root[0] + root[1]])   # the root pane's format
    parent[0xC:0x24] = name.encode().ljust(24, b"\0")[:24]
    struct.pack_into("<fff", parent, 0x2C, x, 0.0, 0.0)
    struct.pack_into("<fff", parent, 0x38, 0.0, 0.0, 0.0)
    struct.pack_into("<ff", parent, 0x44, scale_x, 1.0)
    out[start:end] = parent + b"pas1" + struct.pack("<I", 8) + out[start:end] + b"pae1" + struct.pack("<I", 8)
    struct.pack_into("<I", out, 0xC, len(out))
    struct.pack_into("<H", out, 0x10, struct.unpack_from("<H", out, 0x10)[0] + 3)


def widen_scissors(layout, scale):
    """A screen-wide scissor is scaled to the canvas by a parent, so that the size its animations write still counts
    (the course card wipes off by its width). A pane inside takes the scale off its contents again."""
    out = bytearray(layout)
    names = [pane_name(out, at) for at, tag, _ in sections(out) if tag == b"scr1"
             and struct.unpack_from("<f", out, at + 0x4C)[0] >= 1900.0
             and pane_name(out, at).startswith(("S_All", "S_BG"))]
    for name in names:
        table = list(sections(out))
        i = next(i for i, (at, tag, _) in enumerate(table) if tag == b"scr1" and pane_name(out, at) == name)
        x = struct.unpack_from("<f", out, table[i][0] + 0x2C)[0]
        first, end = children_end(table, i)
        if end > first:   # inside the scissor's own pas1 ... pae1
            start, stop = table[first][0] + table[first][2], table[end - 1][0]
            wrap(out, start, stop, "UWI_" + name, x * (1.0 - scale) / scale, 1.0 / scale)
        table = list(sections(out))
        i = next(i for i, (at, tag, _) in enumerate(table) if tag == b"scr1" and pane_name(out, at) == name)
        end = children_end(table, i)[1]
        wrap(out, table[i][0], table[end][0] if end < len(table) else len(out), "UWS_" + name, 0.0, scale)
    return out


def anchor(name, layout, shift, missing):
    """Each listed pane, with its children, under a new pane moved by +-shift."""
    out = bytearray(layout)
    for target, side in ANCHOR.get(name, ()):
        table = list(sections(out))
        found = [i for i, (at, tag, _) in enumerate(table) if tag in PANE_TAGS and pane_name(out, at) == target]
        if len(found) != 1 or in_alignment(out, table, found[0]):
            missing.append("%s/%s" % (name, target))
            continue
        end = children_end(table, found[0])[1]
        wrap(out, table[found[0]][0], table[end][0] if end < len(table) else len(out), "UW_" + target, side * shift, 1.0)
    return out


def patch_archive(name, archive, aspect, background, missing):
    canvas = float(round(1080 * aspect))
    changed = {}
    for entry, _, start, end in sarc_nodes(archive):
        if not entry.startswith("blyt/") or not entry.endswith(".bflyt"):
            continue
        old = archive[start:end]
        layout = bytearray(old)
        widen_canvas(layout, canvas)
        captures = widen_captures(layout, canvas / 1920.0)
        if entry == "blyt/%s.bflyt" % name:
            widen_panes(name, layout, background / (16 / 9), missing, captures)
            if name == "Title":
                widen_title(layout, (canvas - 1920.0) / 2, missing)
            layout = anchor(name, layout, (canvas - 1920.0) / 2, missing)
        layout = widen_scissors(layout, canvas / 1920.0)
        if bytes(layout) != old:
            changed[entry] = bytes(layout)
    return sarc_replace(archive, changed) if changed else None


def grow_sizes(table, growth):
    """The game sizes each file's load buffer from RESTBL: a grown file needs its entry grown."""
    if table[:6] != b"RESTBL":
        raise ValueError("not a RESTBL")
    _, name_length, crcs, names = struct.unpack_from("<IIII", table, 6)
    out = bytearray(table)
    left = {zlib.crc32(path.encode()): (path, size) for path, size in growth.items()}
    for i in range(crcs):
        crc, size = struct.unpack_from("<II", table, 0x16 + 8 * i)
        if crc in left:
            struct.pack_into("<I", out, 0x16 + 8 * i + 4, size + left.pop(crc)[1])
    at = 0x16 + 8 * crcs
    for _ in range(names):
        path = table[at:at + name_length].split(b"\0")[0].decode()
        crc = zlib.crc32(path.encode())
        if crc in left:
            size = struct.unpack_from("<I", table, at + name_length)[0]
            struct.pack_into("<I", out, at + name_length, size + left.pop(crc)[1])
        at += name_length + 4
    if left:
        raise ValueError("not in the size table: %s" % sorted(path for path, _ in left.values()))
    return bytes(out)


def folder_files(romfs):
    """({layout name: its reader}, {size table name: its reader}) of a romfs folder"""
    def reader(path):
        def read():
            with open(path, "rb") as f:
                return f.read()
        return read

    def named(*parts):
        return {os.path.basename(p): reader(p) for p in sorted(glob.glob(os.path.join(glob.escape(romfs), *parts)))}

    return named("Layout", "*" + SUFFIX), named("System", "Resource", TABLES)


def index_files(index):
    """The same of a direct-read game folder: the files in the .nup, through its index (nx2/nup.py IndexedRomfs)"""
    def named(folder, pattern):
        return {name: (lambda path=folder + name: index.read(path))
                for name, is_dir in index.listdir(folder) if not is_dir and fnmatch.fnmatchcase(name, pattern)}

    return named("Layout/", "*" + SUFFIX), named("System/Resource/", TABLES)


def generate(romfs, out, say=print, files=None):
    """Both variants under out/. Returns the panes the tables name that this game does not have."""
    sources, tables = files or folder_files(romfs)
    if not sources or not tables:
        raise ValueError("no Switch 2 Edition layouts in %s" % romfs)
    shutil.rmtree(out, ignore_errors=True)
    archives = {name: decompress(read()) for name, read in sources.items()}
    missing = []
    for variant, (aspect, background) in VARIANTS.items():
        folder = os.path.join(out, variant)
        os.makedirs(os.path.join(folder, "Layout"))
        growth, written, absent = {}, 0, []
        for filename, archive in archives.items():
            name = filename[:-len(SUFFIX)]
            new = patch_archive(name, archive, aspect, background, absent)
            if new is None:
                continue
            with open(os.path.join(folder, "Layout", filename), "wb") as f:
                f.write(compress(new))
            written += 1
            if len(new) > len(archive):
                growth["Layout/" + filename[:-3]] = len(new) - len(archive) + 0x2000
        for table_name, read in tables.items():
            table = grow_sizes(decompress(read()), growth)
            target = os.path.join(folder, "System", "Resource", table_name)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with open(target, "wb") as f:
                f.write(compress(table))
        say("wide UI %s: %d layouts, %d moved panes grew them" % (variant, written, len(growth)))
        missing = absent
    with open(os.path.join(out, STAMP), "w", encoding="ascii") as f:
        f.write(VERSION + "\n")
    return missing


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--game", required=True, help="the game folder (it holds romfs)")
    parser.add_argument("--marked", action="store_true", help=argparse.SUPPRESS)   # (v0.1.1-alpha.62's builds pass it)
    args = parser.parse_args(argv)
    romfs, out = os.path.join(args.game, "romfs"), os.path.join(args.game, "wide_ui")
    index = os.path.join(args.game, "wondershot_romfs.idx")
    if os.path.isfile(index):   # (direct reads: no romfs folder)
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import nup
        with nup.IndexedRomfs(index) as game:
            missing = generate(index, out, files=index_files(game))
    else:
        missing = generate(romfs, out)
    if missing:
        print("panes not found (left as they are):", ", ".join(missing))
    return 0


if __name__ == "__main__":
    sys.exit(main())
