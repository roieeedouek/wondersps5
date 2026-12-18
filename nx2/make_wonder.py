"""Wondershot: a game folder from the player's own copy of Super Mario Bros. Wonder - Nintendo Switch 2 Edition. What the builder app
(builder/WondershotBuilder) runs:

    python -I nx2/make_wonder.py --check --game <.nup or folder>
    python -I nx2/make_wonder.py --game <.nup or folder> --out <folder> [--work <folder>] [--tools <folder>] [--jobs <n>]
                                 [--game-files link|copy]
    python -I nx2/make_wonder.py --check-update                      (is there a newer Wondershot release on GitHub?)
    python -I nx2/make_wonder.py --update-builder <tag>              (install and report the new Builder app's path)
    ... --update-to <tag> --update-url <url>                         (with a build: the release's sources first, then what changed)
    python -I nx2/make_wonder.py --hdr-only --out <folder>            (only the HDR shaders, for a folder built already)
    python -I nx2/make_wonder.py --relink --out <folder> [--game <.nup>]  (a direct-read folder whose .nup moved: the .nup it was
                                 built from, given or found inside the folder, is named again; nothing is built or unpacked)
    python -I nx2/make_wonder.py --check-relink --out <folder> [--game <.nup>]   (the same, only said: @@relink ok|bad <text>)

--game is the game's .nup, or a folder holding its exefs/ and romfs/ (and dlc/romfs, with the Rosalina and Bellabel Park
content, when the player has it). The folder is read in place; nothing of it is copied into the repository, and no game data ever
comes with the tools. The folder made holds wonder.exe and all it needs: started with a double click.

The steps are the ones the author ran by hand: the build tools (tools.lock: the compiler, the libraries), the game's files, the
translation of its code (nx2/lift.py), the compile (nx2/build.py), and the game folder put together. Lines the app reads, each on its
own line of stdout:

    @@stage <id> <text>      a step begins: tools, dump, lift, compile, files (copy mode), layer (an add-on put over
                             the romfs), assemble, hdr, finish
    @@progress <0..1>        how far the whole build is
    @@files <done> <total>   completed compilation jobs, including cache hits
    @@eta <seconds>          the compile's time left
    @@check <ok|bad> <text>  (--check) the answer
    @@relink ok <text>       (--relink, --check-relink) the answer; a refusal is an @@error line
    @@update <available|current|dev|unknown> <tag> <url>   (--check-update) the answer
    @@builder-update <tag>  (--check-update) a newer Builder app is available
    @@builder-ready <exe>   (--update-builder) the new Builder app
    @@done <folder>          finished
    @@error <text>           stopped
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PY = [sys.executable, "-I", "-u", "-X", "utf8"]
LINUX = sys.platform == "linux"
EXE, VK = ("longshot", "longshot_vk.so") if LINUX else ("wonder.exe", "wonder_vk.dll")
# (the build the patches were made from: the Switch 2 Edition's main module. The hooks are keyed to its addresses)
SUPPORTED_BUILD = "ec47e6f8"

# the share of the whole build each step is, for the bar
SPAN = {"keep": (0.00, 0.03), "update": (0.00, 0.03), "tools": (0.03, 0.07), "dump": (0.07, 0.13), "lift": (0.13, 0.30), "compile": (0.30, 0.90),
        "files": (0.90, 0.92), "layer": (0.92, 0.94), "assemble": (0.94, 0.955), "hdr": (0.955, 0.97),
        "shader-census": (0.97, 0.98), "shaders": (0.98, 0.995)}
LIFT_STEPS = 7   # (nx2/lift.py's "lift: <step> in <s>" lines)
prepare_title = None


def say(*words):
    print(" ".join(str(w) for w in words), flush=True)


def fail(text):
    say("@@error", text)
    sys.exit(1)


def stage(name, text):
    global prepare_title
    if prepare_title is not None:
        prepare_title = text
    say("@@stage", name, text)
    progress(name, 0.0)


def progress(name, fraction):
    lo, hi = SPAN.get(name, (1.0, 1.0))
    value = "%.4f" % (lo + (hi - lo) * max(0.0, min(1.0, fraction)))
    if prepare_title is not None:
        say("progress", value, prepare_title)
    else:
        say("@@progress", value)


def run(cmd, env=None, on_line=None, cwd=ROOT):
    """A child process whose lines come to on_line (and to the log); raises SystemExit with its tail when it fails"""
    p = subprocess.Popen(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                         errors="replace", creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    tail = []
    reason = ''
    for line in p.stdout:
        line = line.rstrip("\r\n")
        if line.startswith("@@"):
            if line.startswith("@@error "):
                reason = line[len("@@error "):].strip() or reason
            if on_line:
                on_line(line)
            continue
        say(line)
        tail = (tail + [line])[-12:]
        if on_line:
            on_line(line)
    if p.wait() != 0:
        if reason:
            fail(reason)
        fail("%s stopped (exit code %d). The last lines:\n%s" % (os.path.basename(next((c for c in cmd if c.endswith(".py")), cmd[0])),
                                                                 p.returncode, "\n".join(tail)))


# ---- the game ----
def read_head(path, n=0x60):
    with open(path, "rb") as f:
        return f.read(n)


def module_id(main):
    head = read_head(main)
    if head[:4] != b"NSO0":
        return None
    return head[0x40:0x60].hex()


def dump_folders(game):
    """(exefs, romfs, dlc romfs or None) of a folder dump; None for each that is not there"""
    exefs, romfs = os.path.join(game, "exefs"), os.path.join(game, "romfs")
    dlc = os.path.join(game, "dlc", "romfs")
    return (exefs if os.path.isdir(exefs) else None, romfs if os.path.isdir(romfs) else None, dlc if os.path.isdir(dlc) else None)


HEAP_DEFS = ("Product.Nin_Ounce_NVN2.HeapDef.byml.zs", "Default.Nin_Ounce_NVN2.HeapDef.byml.zs")


def has_heap_def(romfs):
    """The game needs its Switch 2 heap sizes to finish starting."""
    heap_dir = os.path.join(romfs, "System", "HeapSize")
    return any(os.path.isfile(lp(os.path.join(heap_dir, name))) for name in HEAP_DEFS)


def needs_layering(romfs, dlc):
    """A dump unpacked title by title: romfs is the Switch 1 game's, and the Switch 2 Edition's own files (its heap definition,
    the Nin_Ounce_NVN2 assets, newer copies of many others) are in the add-on 010015100B515001, which says so with
    System/AocUpgradeVersion.txt. A .nup's romfs has the add-on over the game's files already; for this layout the build puts it
    over them in the game folder (layer_romfs). The player's dump is never written."""
    return (bool(dlc) and not has_heap_def(romfs) and has_heap_def(dlc)
            and os.path.isfile(lp(os.path.join(dlc, "System", "AocUpgradeVersion.txt"))))


def has_heap_names(names):
    return any("System/HeapSize/" + name in names for name in HEAP_DEFS)


def names_need_layering(romfs, dlc):
    """needs_layering, for the file names of a .nup's titles"""
    return (bool(dlc) and not has_heap_names(romfs) and has_heap_names(dlc) and "System/AocUpgradeVersion.txt" in dlc)


def romfs_boot_error(romfs, dlc=None):
    if has_heap_def(romfs) or needs_layering(romfs, dlc):
        return None
    return HEAP_ERROR


HEAP_ERROR = ("This RomFS is missing the Switch 2 heap definition (System/HeapSize/%s or %s). "
            "Wondershot cannot start without it. Select a complete Switch 2 Edition dump or its .nup." % HEAP_DEFS)


def nup_tools():
    sys.path.insert(0, HERE)
    import nup
    return nup


def nup_build_id(n, title):
    """The build id of the title's executable, read from the .nup without extracting it; None when it is not a module"""
    for name, record in n.walk(title["exefs"]):
        if name == "main":
            head = n.head(record, 0x60, name)
            return head[0x40:0x60].hex() if len(head) == 0x60 and head[:4] == b"NSO0" else None
    return None


def check(game, work, tools):
    """@@check ok|bad: is this the game, and a version the tools can read"""
    if os.path.isdir(game):
        exefs, romfs, dlc = dump_folders(game)
        if not exefs or not romfs:
            say("@@check", "bad", "This folder has no exefs and romfs folders. Choose the one with the game's files in it, or its .nup file.")
            return
        main = os.path.join(exefs, "main")
        if not os.path.exists(main):
            say("@@check", "bad", "There is no exefs\\main in this folder: it isn't a game dump.")
            return
        bid = module_id(main)
        if bid is None:
            say("@@check", "bad", "exefs\\main isn't a game executable the tools can read (it may be compressed: use the game's .nup instead).")
            return
        if not bid.startswith(SUPPORTED_BUILD):
            say("@@check", "bad", "This is build %s. Wondershot is made for build %s of the Switch 2 Edition." % (bid[:8], SUPPORTED_BUILD))
            return
        error = romfs_boot_error(romfs, dlc)
        if error:
            say("@@check", "bad", error)
            return
        extra = " With the Rosalina and Bellabel Park content." if dlc else " Without the Rosalina and Bellabel Park content (no dlc\\romfs)."
        if needs_layering(romfs, dlc):
            extra += " The Switch 2 Edition's files are in the add-on: the build puts them over the romfs in the game folder."
        say("@@check", "ok", "Super Mario Bros. Wonder – Nintendo Switch 2 Edition, build %s.%s" % (bid[:8], extra))
        return
    if not os.path.isfile(game) or not game.lower().endswith(".nup"):
        say("@@check", "bad", "Choose a folder with your game's exefs and romfs, or the game's .nup file.")
        return
    _nup = nup_tools()
    try:
        n = _nup.Nup(game)
    except (OSError, ValueError, SystemExit, IndexError) as error:
        say("@@check", "bad", "This .nup could not be read (%s)." % (str(error) or type(error).__name__))
        return
    try:
        ids = ["%016x" % t["id"] for t in n.titles]
        # (the Switch 2 Edition's program is 040015100b514001. A package with only 010015100b514000 is the Switch 1 game, which
        # circulates under the Switch 2 Edition's name)
        found = _nup.wonder_titles(n)   # (the title the build compiles and reads: the same choice)
        switch1 = any(i[:13] == "010015100b514" and i[13:] == "000" for i in ids)
        bid = nup_build_id(n, found[0]) if found else None
    except (OSError, ValueError, SystemExit, IndexError) as error:
        say("@@check", "bad", "This .nup could not be read (%s)." % (str(error) or type(error).__name__))
        return
    finally:
        n.f.close()
    if not found and switch1:
        say("@@check", "bad", "This .nup is the Nintendo Switch 1 version of Super Mario Bros. Wonder (title 010015100B514000), "
            "whatever its file name says. Wondershot is made from the Nintendo Switch 2 Edition, whose own package has the title "
            "040015100B514001. A Switch 1 package cannot be used.")
        return
    if not found:
        say("@@check", "bad", "This .nup isn't Super Mario Bros. Wonder – Nintendo Switch 2 Edition (it holds %s)." % ", ".join(ids))
    elif bid is None:
        say("@@check", "bad", "The .nup's exefs/main isn't a game executable the tools can read.")
    elif not bid.startswith(SUPPORTED_BUILD):
        say("@@check", "bad", "This is build %s. Wondershot is made for build %s of the Switch 2 Edition." % (bid[:8], SUPPORTED_BUILD))
    else:
        extra = (" Reading from the .nup includes the Rosalina and Bellabel Park content; Copy and Link extract the game only."
                 if found[1] else "")
        say("@@check", "ok", "Super Mario Bros. Wonder – Nintendo Switch 2 Edition (.nup), build %s.%s" % (bid[:8], extra))


# ---- releases of the port (github.com/Kendoismebutmaybenot/wondershot) ----
REPO = "Kendoismebutmaybenot/wondershot"
# what a release replaces under the tools folder: the sources the build reads. third_party merges (its prebuilt files from tools.lock
# live in the same folders); the rest is swapped whole, the old one put back when the new one cannot be copied
UPDATE_DIRS = ("gpu", "host", "nx2", "scripts", "third_party", "assets/profiles", "assets/pipeline_states", "builder/setup")
UPDATE_FILES = ("tools.lock", "requirements.txt", "LICENSE", "README.md")
UPDATE_HOSTS = ("api.github.com", "github.com", "codeload.github.com")
UPDATE_MAX = 600 << 20   # cap on a source archive
BUILDER_MAX = 1900 << 20   # cap on a Builder package (it carries every build tool; a GitHub release file is at most 2 GiB)
BUILDER_TAG = re.compile(r"v\d+\.\d+\.\d+(?:-(?:alpha|beta|rc)\.?\d+)?")


def read_version(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.readline().strip() or "dev"
    except OSError:
        return "dev"


def installed_version(tools):
    return read_version(os.path.join(tools, "version.txt"))


PRE_STAGES = ("alpha", "beta", "rc")   # (a pre-release's kinds, in order: v1.0.0-alpha2 < -beta1 < -rc1 < v1.0.0)


def version_key(tag):
    """(numbers, final, stage, its number) of v1.2.3, v1.2.3-alpha2 or 1.2.3-rc1: pre-releases come before their release, in
    PRE_STAGES order, then by their number"""
    m = re.match(r"v?(\d+(?:\.\d+)*)(.*)$", tag.strip())
    if not m:
        return None
    numbers = tuple(int(n) for n in m.group(1).split("."))
    pre = m.group(2).lstrip("-+.").strip().lower()
    if not pre:
        return (numbers, 1, 0, 0)
    pm = re.match(r"([a-z]*)\.?(\d*)", pre)
    stage = PRE_STAGES.index(pm.group(1)) if pm.group(1) in PRE_STAGES else 0
    return (numbers, 0, stage, int(pm.group(2) or 0))


def newer(tag, have):
    a, b = version_key(tag), version_key(have)
    if a is None:
        return False
    return b is None or a > b


def github_json(url):
    import json
    req = urllib.request.Request(url, headers={"User-Agent": "WondershotBuilder", "Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(req, timeout=20) as r:
        return json.load(r)


def builder_release(app):
    if not os.path.isfile(os.path.join(app, "WondershotBuilder.exe")):
        return "dev"
    return read_version(os.path.join(app, "builder_version.txt"))


def builder_asset(release):
    tag = release.get("tag_name", "")
    if release.get("draft") or not isinstance(tag, str) or not BUILDER_TAG.fullmatch(tag):
        return None
    name = "WondershotBuilder-%s.zip" % tag
    url = "https://github.com/%s/releases/download/%s/%s" % (REPO, tag, name)
    for asset in release.get("assets", []):
        digest, size = asset.get("digest") or "", asset.get("size")
        if (asset.get("name") == name and asset.get("state") == "uploaded" and asset.get("browser_download_url") == url
                and isinstance(digest, str) and re.fullmatch(r"sha256:[a-f0-9]{64}", digest)
                and type(size) is int and 0 < size <= BUILDER_MAX):
            return url, digest[7:], size
    return None


def check_update(tools):
    """@@update available <tag> <sources url> | current <tag> | dev | unknown <why>: a newer release of the port than this one?"""
    have = installed_version(tools)
    app_version = builder_release(os.path.dirname(tools))
    if have == app_version == "dev":
        say("@@update", "dev")
        return
    try:
        # (every release, pre-releases too: GitHub's /releases/latest leaves those out, and the alphas are pre-releases)
        releases = github_json("https://api.github.com/repos/%s/releases?per_page=30" % REPO)
    except urllib.error.HTTPError as error:
        if error.code == 404:   # (no such repository yet)
            say("@@update", "current", have)
        else:
            say("@@update", "unknown", "GitHub said %d" % error.code)
        return
    except (OSError, ValueError) as error:
        say("@@update", "unknown", str(error).replace("\n", " "))
        return
    tag, url, app_tag = "", "", ""
    for release in releases if isinstance(releases, list) else []:
        t, u = str(release.get("tag_name", "")), str(release.get("zipball_url", ""))
        if release.get("draft") or not t or version_key(t) is None:
            continue
        if u and (not tag or newer(t, tag)):
            tag, url = t, u
        if app_version != "dev" and newer(t, app_tag or app_version) and builder_asset(release):
            app_tag = t
    if app_tag:
        say("@@builder-update", app_tag)
    if have == "dev":
        say("@@update", "dev")
    elif tag and url and newer(tag, have):
        say("@@update", "available", tag, url)
    else:
        say("@@update", "current", have)


def _reserved_builder_name(name):
    """Reject names Windows cannot safely create, including on Python before 3.13."""
    import ntpath

    isreserved = getattr(ntpath, "isreserved", None)
    if isreserved is not None:
        return isreserved(name)
    if name.endswith((" ", ".")) or any(ord(c) < 32 or c in '<>:"/\\|?*' for c in name):
        return True
    stem = name.split(".", 1)[0].rstrip(" ").upper()
    if stem in {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"}:
        return True
    return len(stem) == 4 and stem[:3] in {"COM", "LPT"} and stem[3] in "123456789\u00b9\u00b2\u00b3"


def extract_builder(archive, dest):
    """Unpack the package's single top folder into an empty staging directory."""
    import stat

    with zipfile.ZipFile(archive) as package:
        entries = package.infolist()
        if not entries or sum(e.file_size for e in entries) > 3 * BUILDER_MAX:
            raise ValueError("The Builder ZIP is empty or expands beyond the update size limit.")
        root = entries[0].filename.split("/")[0]
        last = -1
        for index, entry in enumerate(entries):
            percent = index * 100 // len(entries)
            if percent != last:
                say("@@builder-progress", "Unpacking", str(percent) + "%")
                last = percent
            parts = entry.filename.rstrip("/").split("/")
            if (parts[0] != root or any(not p or p in (".", "..") or "\\" in p or _reserved_builder_name(p) for p in parts)
                    or stat.S_ISLNK(entry.external_attr >> 16) or (len(parts) == 1 and not entry.is_dir())):
                raise ValueError("The Builder ZIP has an invalid file path.")
            target = os.path.join(dest, *parts[1:])
            if entry.is_dir():
                os.makedirs(target, exist_ok=True)
            else:
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with package.open(entry) as source, open(target, "xb") as output:
                    shutil.copyfileobj(source, output)


def install_builder(tools, tag):
    from tempfile import TemporaryDirectory
    from urllib.parse import urlparse

    app = os.path.dirname(tools)
    have = builder_release(app)
    if have == "dev" or not BUILDER_TAG.fullmatch(tag) or not newer(tag, have):
        raise ValueError("This is not a newer packaged Wondershot Builder release.")
    release = github_json("https://api.github.com/repos/%s/releases/tags/%s" % (REPO, tag))
    asset = builder_asset(release) if release.get("tag_name") == tag else None
    if asset is None:
        raise ValueError("GitHub has no verified Builder ZIP for %s." % tag)
    url, expected_hash, size = asset
    root = os.path.dirname(app)
    if os.path.basename(root) != "WondershotBuilder-updates":
        root = os.path.join(root, "WondershotBuilder-updates")
    # A finishing Builder can remove the empty staging root between mkdir and mkdtemp.
    # Once our download directory exists, its non-recursive cleanup cannot remove it.
    for attempt in range(3):
        os.makedirs(root, exist_ok=True)
        try:
            download = TemporaryDirectory(prefix="download-", dir=root)
            break
        except FileNotFoundError:
            if attempt == 2:
                raise
    with download as temp:
        archive = os.path.join(temp, "builder.zip")
        req = urllib.request.Request(url, headers={"User-Agent": "WondershotBuilder"})
        digest, got = hashlib.sha256(), 0
        with urllib.request.urlopen(req, timeout=60) as response, open(archive, "wb") as output:
            address = urlparse(response.geturl())
            if address.scheme != "https" or address.hostname not in ("github.com", "release-assets.githubusercontent.com",
                                                                       "objects.githubusercontent.com"):
                raise ValueError("The Builder ZIP download left GitHub.")
            last = -1
            while chunk := response.read(1 << 20):
                got += len(chunk)
                if got > size:
                    raise ValueError("The Builder ZIP is larger than GitHub reported.")
                digest.update(chunk)
                output.write(chunk)
                percent = got * 100 // size
                if percent != last:
                    say("@@builder-progress", "Downloading", str(percent) + "%")
                    last = percent
        if got != size or digest.hexdigest() != expected_hash:
            raise ValueError("The Builder ZIP did not match GitHub's SHA-256 and size.")
        staged = os.path.join(temp, "unpacked")
        extract_builder(archive, staged)
        needed = ("WondershotBuilder.dll", "WondershotBuilder.runtimeconfig.json", "tools/python/python.exe", "tools/nx2/make_wonder.py")
        if (builder_release(staged) != tag or installed_version(os.path.join(staged, "tools")) != tag
                or not all(os.path.isfile(os.path.join(staged, p)) for p in needed)):
            raise ValueError("The ZIP does not contain a complete Builder for %s." % tag)
        dest = os.path.join(root, "%s-%s" % (tag, os.path.basename(temp).removeprefix("download-")))
        os.rename(staged, dest)
    say("@@builder-ready", os.path.join(dest, "WondershotBuilder.exe"))


def apply_update(tools, tag, url):
    """The release's sources over the tools folder's (the compiler and libraries stay), then its tag as the version"""
    from urllib.parse import urlparse
    host = urlparse(url)
    if host.scheme != "https" or host.hostname not in UPDATE_HOSTS or REPO.lower() not in url.lower():
        fail("The update's address is not a Wondershot release on GitHub.")
    stage("update", "Downloading Wondershot %s" % tag)
    tmp = os.path.join(tools, ".update")
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    archive = os.path.join(tmp, "release.zip")
    try:
        req = urllib.request.Request(url, headers={"User-Agent": "WondershotBuilder"})
        got = 0
        with urllib.request.urlopen(req, timeout=60) as r, open(archive, "wb") as f:
            total = int(r.headers.get("Content-Length") or 0)
            while True:
                chunk = r.read(1 << 20)
                if not chunk:
                    break
                got += len(chunk)
                if got > UPDATE_MAX:
                    fail("The download is larger than a Wondershot release can be.")
                f.write(chunk)
                if total:
                    progress("update", 0.8 * got / total)
    except OSError as error:
        fail("Wondershot %s could not be downloaded (%s). Check the internet connection and try again." % (tag, error))
    new = os.path.join(tmp, "new")
    with zipfile.ZipFile(archive) as z:
        names = z.namelist()
        top = names[0].split("/")[0] + "/" if names else ""
        for name in names:
            rel = name[len(top):] if name.startswith(top) else ""
            parts = rel.split("/")
            if not rel or rel.endswith("/") or ".." in parts or os.path.isabs(rel) or ":" in rel:
                continue   # (nothing outside the folder it unpacks into)
            if not (any(rel == d or rel.startswith(d + "/") for d in UPDATE_DIRS) or rel in UPDATE_FILES):
                continue
            target = os.path.join(new, *parts)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with z.open(name) as src, open(target, "wb") as dst:
                shutil.copyfileobj(src, dst)
    progress("update", 0.9)
    if not os.path.isfile(os.path.join(new, "nx2", "make_wonder.py")):
        shutil.rmtree(tmp, ignore_errors=True)
        fail("That release has no nx2/make_wonder.py: it is not a release this builder can build.")
    for rel in UPDATE_DIRS:
        src, dst = os.path.join(new, *rel.split("/")), os.path.join(tools, *rel.split("/"))
        if not os.path.isdir(src):
            continue
        if rel == "third_party":
            shutil.copytree(src, dst, dirs_exist_ok=True)
            continue
        old = dst + ".old"
        shutil.rmtree(old, ignore_errors=True)
        had = os.path.isdir(dst)
        if had:
            os.rename(dst, old)
        try:
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copytree(src, dst)
        except OSError as error:
            shutil.rmtree(dst, ignore_errors=True)
            if had:
                os.rename(old, dst)
            fail("The update could not be put in place (%s). Nothing was changed." % error)
        shutil.rmtree(old, ignore_errors=True)
    for f in UPDATE_FILES:
        if os.path.isfile(os.path.join(new, f)):
            shutil.copyfile(os.path.join(new, f), os.path.join(tools, f))
    with open(os.path.join(tools, "version.txt"), "w", encoding="utf-8") as f:
        f.write(tag + "\n")
    shutil.rmtree(tmp, ignore_errors=True)
    progress("update", 1.0)
    say("Wondershot %s's sources are in place" % tag)


# ---- the build tools (tools.lock) ----
def lock_tools(system="windows-x64"):
    """[(name, sha256, size, dest folder name, prefix, [urls])] of tools.lock for this system"""
    out = []
    with open(os.path.join(ROOT, "tools.lock"), encoding="utf-8") as f:
        for line in f:
            w = line.split()
            if len(w) >= 9 and w[0] == "tool" and w[3] == system:
                dest = w[6].replace("\\", "/").split("/tools/", 1)[-1] if "/tools/" in w[6] else w[6]
                out.append((w[1], w[4], int(w[5]), dest, w[7], w[8:]))
    return out


def download(urls, sha, size, target, progress_cb):
    last = None
    for url in urls:
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "WondershotBuilder"})
            h, got = hashlib.sha256(), 0
            with urllib.request.urlopen(req, timeout=60) as r, open(target, "wb") as f:
                while True:
                    chunk = r.read(1 << 20)
                    if not chunk:
                        break
                    f.write(chunk)
                    h.update(chunk)
                    got += len(chunk)
                    progress_cb(got / size if size else 0)
            if h.hexdigest() == sha and got == size:
                return
            last = "the file from %s was not the one expected" % url.split("/")[2]
        except OSError as error:
            last = "%s: %s" % (url.split("/")[2], error)
    raise OSError("A build tool could not be downloaded (%s). Check the internet connection and try again." % last)


# (a file each tool has once it is there: third_party's folder is also the sources' own, so the folder alone says nothing)
MARKERS = {"llvm-mingw": os.path.join("bin", "clang.exe"), "cpm": "", "third_party": os.path.join("sdl2", "SDL3.dll")}


# SHA-256 values derived from the pinned llvm-mingw archive in tools.lock.
# Keep this manifest in sync when changing that archive, including its archive hash.
LLVM_ARCHIVE_SHA256 = "552191b5754c49a5a20723276a6fc56541ea1922c4c50b7b669022333fc1b40f"
LLVM_ESSENTIALS = {
    'bin/clang.exe': 'd05fee2c3f79b15d998d3c3413c76aabd416ec789edff89c8f698a8be44a3970',
    'bin/clang++.exe': 'd05fee2c3f79b15d998d3c3413c76aabd416ec789edff89c8f698a8be44a3970',
    'bin/clang-23.exe': '77aab5c58e0e9b240d9a81a2e31a1f6d026eefc55a54d68bc39d6d9532672c05',
    'bin/ld.lld.exe': '6bfddbca74e3ce9b12fc8e631a0454620b283a53a4d75b1be34580cacec46204',
    'bin/llvm-ar.exe': '611554b9fd2042f2698b841bacddd597a2fcac43f173ee06a00b3ebd26afdded',
    'bin/llvm-ranlib.exe': '611554b9fd2042f2698b841bacddd597a2fcac43f173ee06a00b3ebd26afdded',
    'bin/llvm-nm.exe': '55b1910d5b1e2e95cec6d39835c21adc7b744686addbe7b849e43d6dd3ce46e2',
    'bin/llvm-objcopy.exe': 'f2e33cf583d9129b8a672c971b8cafb55a6d2243617c64ad67cd22b9356708d9',
    'bin/llvm-rc.exe': '431ff88b3a2e252199f015908c7fda81112740ae3018125882c80d3ad49d29de',
    'bin/llvm-cxxfilt.exe': 'b0f303426b6d4918ede31aa20e433c97cc8abb04b961715d86a7e828d6f5e5a5',
    'bin/libLLVM-23.dll': 'd11892bede4cbc0f78e8277b4d9f89930f1cd726f0c2b2ffa009003b446ea05d',
    'bin/libclang-cpp.dll': '4dc97058739797618bcde7f1d9da18690c2ffb668390f5856c3166bc67b83f72',
    'bin/libc++.dll': 'a0f7544c848fd671657423163220de50c2cd3ade55344a30846679759a795d0e',
    'bin/libwinpthread-1.dll': '81d1bd9bffa48b5647d2bc47febecfdc18a4788da78c2047e3b581865cb87172',
    'bin/libunwind.dll': '609c7eec28fb7e53c49b6d9affd5c0332c2997824a1eb8ba064dbaf2013140c4',
}


def llvm_problem(folder):
    """First missing, unreadable or corrupted essential compiler tool, or None."""
    for relative, expected in LLVM_ESSENTIALS.items():
        try:
            with open(os.path.join(folder, *relative.split("/")), "rb") as f:
                if hashlib.file_digest(f, "sha256").hexdigest() != expected:
                    return relative
        except OSError:
            return relative
    return None


def ensure_tools(tools):
    """Find packaged Linux tools or prepare the Windows Builder's tool cache."""
    if LINUX:
        sys.path.insert(0, os.path.join(ROOT, "builder", "linux"))
        import linux_tools
        found, error = linux_tools.ensure(True, linux_tools.text_say())
        if error:
            fail(error)
        os.environ.update(linux_tools.environment(found))
        return
    os.makedirs(tools, exist_ok=True)
    needed = [t for t in lock_tools() if t[0] != "python" and t[3] in MARKERS]
    for name, sha, _, dest, _, _ in needed:
        if dest == "llvm-mingw" and sha != LLVM_ARCHIVE_SHA256:
            fail("The compiler integrity manifest does not match tools.lock. Update the Builder.")
    todo = []
    for t in needed:
        folder = os.path.join(tools, t[3])
        bad = llvm_problem(folder) if t[3] == "llvm-mingw" else None
        if bad or not os.path.exists(os.path.join(folder, MARKERS[t[3]])):
            if bad and os.path.isdir(folder):
                say("Repairing the compiler: %s is missing or damaged" % bad)
            todo.append(t)
    total = sum(t[2] for t in todo) or 1
    done = 0
    for name, sha, size, dest, prefix, urls in todo:
        say("fetching %s %s (%d MB)" % (name, dest, size // 1000000))
        zpath = os.path.join(tools, dest + ".download.zip")
        base = done
        try:
            download(urls, sha, size, zpath, lambda f: progress("tools", (base + f * size) / total))
        except OSError as error:
            fail(str(error))
        part = os.path.join(tools, dest + ".part")
        shutil.rmtree(part, ignore_errors=True)
        with zipfile.ZipFile(zpath) as z:
            z.extractall(part)
        src = part if prefix == "-" else os.path.join(part, prefix)
        if dest == "llvm-mingw":
            bad = llvm_problem(src)
            if bad:
                fail("The downloaded compiler is incomplete or damaged (%s)." % bad)
            target, previous = os.path.join(tools, dest), os.path.join(tools, dest + ".previous")
            if os.path.exists(previous):
                fail("Cannot replace the compiler while %s exists." % previous)
            had = os.path.exists(target)
            if had:
                os.rename(target, previous)
            try:
                os.rename(src, target)
            except OSError:
                if had:
                    os.rename(previous, target)
                raise
            if had:
                shutil.rmtree(previous)
        elif dest == "third_party":   # (beside the sources of the same folder: merged, nothing of them replaced)
            shutil.copytree(src, os.path.join(tools, dest), dirs_exist_ok=True)
        else:
            shutil.rmtree(os.path.join(tools, dest), ignore_errors=True)
            shutil.move(src, os.path.join(tools, dest))
        shutil.rmtree(part, ignore_errors=True)
        os.remove(zpath)
        done += size
        progress("tools", done / total)
    for need, marker in MARKERS.items():
        if not os.path.exists(os.path.join(tools, need, marker)):
            fail("The build tool %s is missing from %s." % (need, tools))


# ---- the build ----
def tool_env(tools, work, exefs, romfs):
    env = dict(os.environ)
    if LINUX:
        env.update(OOT_EXEFS=exefs, OOT_ROMFS=romfs, OOT_WORK=work)
        env.pop("RX_TARGET", None)
        return env
    env.update({
        "LONGSHOT_MINGW": os.path.join(tools, "llvm-mingw"),
        "RX_CPM": os.path.join(tools, "cpm"),
        "OOT_EXEFS": exefs,
        "OOT_ROMFS": romfs,
        "OOT_WORK": work,
        "RX_GUI_EXE": "1",   # (no console window: host/hos_console.c attaches to a terminal that started the game, or shows its own on request)
    })
    if os.path.isdir(os.path.join(tools, "wgpu-native")):
        env["WGPU_NATIVE"] = os.path.join(tools, "wgpu-native")
    ngx = os.path.join(tools, "ngx")
    if os.path.isdir(ngx):
        env["LONGSHOT_NGX_SDK"] = ngx
    env.pop("EMSDK", None)   # (Windows takes the compiler from llvm-mingw: nothing of an emsdk)
    return env


def extract_nup(game, dump):
    """The newest title of a .nup into dump (exefs, romfs), as nx2/nup.py --extract does it"""
    phase = "keep" if prepare_title is not None else "dump"
    stage(phase, "Reading your game's files")

    def on_line(line):
        m = re.search(r"(\d+(?:\.\d+)?)%", line)
        if m:
            progress(phase, float(m.group(1)) / 100)

    run(PY + [os.path.join(HERE, "nup.py"), game, "--extract", dump, "--title", "wonder"], on_line=on_line)


GAME_PATH = [""]   # (the --game the build was started with: written into the folder's wondershot_version.txt)


def nup_dump(game, work):
    """Publish a new extraction only after it succeeds. Keep legacy dumps for games linked to them."""
    info = os.stat(game)
    key = repr((os.path.normcase(os.path.realpath(game)), info.st_size, info.st_mtime_ns))
    dump = os.path.join(work, "dump-" + hashlib.sha256(key.encode("utf-8")).hexdigest()[:24])
    if os.path.isdir(dump):
        say("Using completed NUP extraction:", dump)
        return dump
    legacy = os.path.join(work, "dump")
    exefs, romfs, dlc = dump_folders(legacy)
    if exefs and romfs and os.path.isfile(os.path.join(exefs, "main")) and not romfs_boot_error(romfs, dlc):
        return legacy
    if os.path.isdir(legacy):
        say("Incomplete NUP extraction kept at %s; extracting again." % legacy)
    os.makedirs(work, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="nup-", dir=work) as staging:
        extracted = os.path.join(staging, "dump")
        os.mkdir(extracted)
        extract_nup(game, extracted)
        exefs, romfs, dlc = dump_folders(extracted)
        if not exefs or not romfs:
            fail("The .nup held no exefs and romfs: is it the game's base package?")
        error = romfs_boot_error(romfs, dlc)
        if error:
            fail(error)
        try:
            os.rename(extracted, dump)
        except FileExistsError:
            if not os.path.isdir(dump):
                raise
    return dump


# ---- direct reads: the game reads romfs and the add-on from the .nup, through an index in its folder (host/romfs.h) ----
REPLACED_FOLDERS = ("romfs", "dlc", "wide_ui", "cache", "cache.hdr-aside", "shader_overrides", "build-workspace")


def within(path, folder):
    path, folder = (os.path.normcase(os.path.realpath(p)) for p in (path, folder))
    return path == folder or path.startswith(folder.rstrip(os.sep) + os.sep)


class DirectSource:
    """What a direct-read build takes from the .nup: held open from the first look to the index's writing"""

    def __init__(self, game, out):
        if os.path.isdir(game) or not game.lower().endswith(".nup"):
            fail("Reading from the .nup needs the game's .nup file, not an extracted folder.")
        for name in REPLACED_FOLDERS:
            if within(game, os.path.join(out, name)):
                fail("The build replaces what is in %s: move the .nup out of that folder." % os.path.join(out, name))
        self.nup_module = nup_tools()
        self.game = game
        self.nup = self.nup_module.Nup(game)
        found = self.nup_module.wonder_titles(self.nup)
        if not found:
            fail("This .nup has no Super Mario Bros. Wonder – Nintendo Switch 2 Edition title.")
        self.title, addon = found
        stage("dump", "Listing your game's files")
        self.romfs = self.nup_module.index_entries(self.nup, self.title)
        self.dlc = self.nup_module.index_entries(self.nup, addon) if addon else None
        if names_need_layering(self.romfs, self.dlc):
            self.romfs = {**self.romfs, **self.dlc}
        elif not has_heap_names(self.romfs):
            fail(HEAP_ERROR)

    def exefs(self, work):
        """The title's executables, extracted into the workspace: the only files of the .nup the build needs on disk"""
        info = os.stat(self.game)
        key = repr((os.path.normcase(os.path.realpath(self.game)), info.st_size, info.st_mtime_ns))
        kept = os.path.join(work, "exefs-" + hashlib.sha256(key.encode("utf-8")).hexdigest()[:24])
        if os.path.isfile(os.path.join(kept, "exefs", "main")):
            return os.path.join(kept, "exefs")
        os.makedirs(work, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="nup-", dir=work) as staging:
            extracted = os.path.join(staging, "dump")
            os.mkdir(extracted)
            run(PY + [os.path.join(HERE, "nup.py"), self.game, "--extract", extracted, "--title", "wonder", "--only", "exefs"])
            if not os.path.isfile(os.path.join(extracted, "exefs", "main")):
                fail("The .nup held no game executable: is it the game's base package?")
            os.rename(extracted, kept)
        return os.path.join(kept, "exefs")

    def write(self, out):
        module = self.nup_module
        module.write_index(self.nup, self.romfs, self.game, os.path.join(out, module.ROMFS_INDEX))
        if self.dlc:
            module.write_index(self.nup, self.dlc, self.game, os.path.join(out, module.DLC_INDEX))
        else:
            remove_file(os.path.join(out, module.DLC_INDEX))
        say("%d game files and %d add-on files are read from %s" % (len(self.romfs), len(self.dlc or ()), self.game))

    def stored_path(self, out):
        return self.nup_module.index_nup_path(self.game, out)


def remove_file(path):
    try:
        os.remove(path)
    except FileNotFoundError:
        pass


class CompileProgress:
    """Read one stream per build. Only timed builds emit @@plan and @@file."""
    def __init__(self):
        self.total = self.done = 0
        self.timed = False

    def __call__(self, line):
        if line.startswith("@@eta "):
            say(line)
            return
        if line.startswith("@@plan "):
            # The first number excludes cache hits. Use all jobs, including cached files.
            self.total = int(line.split()[2])
            self.timed = True
            return
        if self.timed:
            if not line.startswith("@@file ") or line.endswith(" failed"):
                return
        else:
            plan = re.match(r"^(\d+) files, \d+ jobs,", line)
            if plan:
                self.total = int(plan[1])
                return
            # build.py prints a separate success line for a job retried alone.
            if not re.match(r"^  .+?\s+\d+ MB\s+\d+s\s+\(\d+s(?:, alone)?\)$", line):
                return
        if self.done < self.total:
            self.done += 1
            say("@@files", self.done, self.total)
            progress("compile", self.done / self.total)


def build(game, out, work, tools, jobs, update=None, files="link"):
    t0 = time.time()
    GAME_PATH[0] = game
    if update:
        apply_update(tools, *update)
    stage("tools", "Getting the build tools")
    ensure_tools(tools)
    progress("tools", 1.0)

    direct = None
    if files == "direct":
        direct = DirectSource(game, out)
        exefs, romfs, dlc = direct.exefs(work), os.path.join(out, "romfs"), None
    elif os.path.isdir(game):
        exefs, romfs, dlc = dump_folders(game)
        if not exefs or not romfs:
            fail("The folder %s has no exefs and romfs folders." % game)
        stage("dump", "Reading your game's files")
    else:
        dump = nup_dump(game, work)
        exefs, romfs, dlc = dump_folders(dump)
        if not exefs or not romfs:
            fail("The .nup held no exefs and romfs: is it the game's base package?")
    check_modules(exefs)
    bid = module_id(os.path.join(exefs, "main")) or ""
    if not bid.startswith(SUPPORTED_BUILD):
        fail("This is build %s of the game. Wondershot is made for build %s." % (bid[:8], SUPPORTED_BUILD))
    error = None if direct else romfs_boot_error(romfs, dlc)   # (direct: checked on the .nup's file names)
    if error:
        fail(error)
    layered = not direct and needs_layering(romfs, dlc)
    if layered:
        say("the romfs has no Switch 2 heap definition and the add-on has the Switch 2 Edition's files: they go over it")
    progress("dump", 1.0)
    pairs = [(src, os.path.join(out, name)) for name, src in (("romfs", romfs), ("dlc", dlc))
             if src and not direct and not (layered and name == "romfs")]
    if files == "copy" or layered:
        check_space(out, pairs if files == "copy" else [],
                    layer_space(os.path.join(out, "romfs"), romfs, dlc, files) if layered else 0)

    env = tool_env(tools, work, exefs, romfs)
    os.makedirs(work, exist_ok=True)

    # the translation of the game's code
    stage("lift", "Translating the game's code")
    steps = [0]

    def lift_line(line):
        if re.match(r"lift: .+ in [\d.]+s \(", line):
            steps[0] += 1
            progress("lift", steps[0] / LIFT_STEPS)

    run(PY + [os.path.join(HERE, "lift.py"), "--exefs", exefs, "--work", work, "--standalone", "--write"], env=env, on_line=lift_line)
    progress("lift", 1.0)

    # the compile
    stage("compile", "Compiling the game for your PC")
    run(PY + [os.path.join(HERE, "build.py"), "--standalone", "--jobs", str(jobs)], env=env, on_line=CompileProgress())
    progress("compile", 1.0)

    # the folder
    stage("assemble", "Putting your game folder together")
    if files == "copy":
        stage("files", "Copying your game's files into the folder")
        copy_game_files(out, pairs)
    if layered:
        stage("layer", "Putting the Switch 2 Edition's files over your romfs")
        layer_romfs(os.path.join(out, "romfs"), romfs, dlc, link=files != "copy")
    assemble(out, work, tools, dlc, romfs, exefs, files, layered, direct)
    make_wide_ui(out)
    make_hdr(out, tools)
    make_shaders(out)
    if prepare_title is None:
        stage("finish", "All set")
        say("@@progress", "1")
    say("built in %.0f minutes" % ((time.time() - t0) / 60))
    say("@@done", out)


def check_modules(exefs):
    """Every module of the exefs is one the tools can read, said here and not as a Python error from the translator"""
    for name in os.listdir(exefs):
        if name == "main.npdm" or name.endswith((".part", ".plain")):
            continue
        head = read_head(os.path.join(exefs, name), 16)
        if head[:4] != b"NSO0":
            fail("The file %s in this dump is not a game module (it starts %s). Try the game's .nup, or another dump of the game." %
                 (name, head.hex()))


def link_or_copy(src, dst):
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def lp(path):
    """A path Windows takes beyond 260 characters (the game's romfs has long ones)"""
    path = os.path.abspath(path)
    if LINUX:
        return path
    return path if path.startswith("\\\\?\\") or len(path) < 240 else "\\\\?\\" + path


def is_link(path):
    return os.path.islink(path) or os.path.isjunction(path)


def copy_plan(src, dst):
    """[(source file, its copy, size)] still to copy from src into dst: a file there of the same size and not older is kept, so
    a build again copies what changed (and a stopped copy goes on where it was)"""
    todo = []
    linked = is_link(dst)   # (a junction of an earlier build reads the dump itself: nothing is there yet, all is to be copied)
    for base, _, names in os.walk(lp(src)):
        rel = os.path.relpath(base, lp(src))
        for n in names:
            f = os.path.join(base, n)
            t = os.path.join(lp(dst), n if rel == "." else os.path.join(rel, n))
            try:
                st = os.stat(f)
                if not linked and os.path.isfile(t) and os.stat(t).st_size == st.st_size and os.stat(t).st_mtime >= st.st_mtime - 2:
                    continue
                todo.append((f, t, st.st_size))
            except OSError:
                todo.append((f, t, 0))
    return todo


def existing_parent(path):
    """path, or the nearest folder above it that is there"""
    path = os.path.abspath(path)
    while path and not os.path.exists(path):
        parent = os.path.dirname(path)
        if parent == path:
            break
        path = parent
    return path


def free_bytes(path):
    """The free space of the drive path is (or would be) on"""
    return shutil.disk_usage(existing_parent(path)).free


def layer_plan(base, addon):
    """{place in the romfs: source file} of base with the add-on over it: where both have a file, the add-on's copy is the one"""
    plan = {}
    for root in (base, addon):
        top = lp(root)
        for folder, _, names in os.walk(top):
            rel = os.path.relpath(folder, top)
            for n in names:
                plan[n if rel == "." else os.path.join(rel, n)] = os.path.join(folder, n)
    return plan


def can_hard_link(dst, *sources):
    try:
        dev = os.stat(existing_parent(dst)).st_dev
        return all(os.stat(src).st_dev == dev for src in sources)
    except OSError:
        return False


def layer_space(dst, base, addon, files):
    """Bytes layer_romfs may write: none when it hard-links (link mode, the dump on the game folder's drive)"""
    if files != "copy" and can_hard_link(dst, base, addon):
        return 0
    total = 0
    for src in layer_plan(base, addon).values():
        try:
            total += os.stat(src).st_size
        except OSError:
            pass
    return total


def layer_romfs(dst, base, addon, link=True):
    """The game folder's romfs as a real folder: base (the Switch 1 game's romfs) with the add-on's files over it, as a .nup's
    romfs is. link: each file a hard link to the dump's own (no space, read in place), copied when it cannot be (another drive);
    otherwise copied. A file already there and the same is kept, so a build again only does what changed; files an earlier
    build left that are no longer in it go. Nothing of the dump is written: a link is only removed, never written through."""
    if os.path.lexists(dst) and is_link(dst):
        (os.unlink if LINUX else os.rmdir)(dst)
    plan = layer_plan(base, addon)
    top = lp(dst)
    os.makedirs(top, exist_ok=True)
    for folder, _, names in os.walk(top):
        rel = os.path.relpath(folder, top)
        for n in names:
            if (n if rel == "." else os.path.join(rel, n)) not in plan:
                os.remove(os.path.join(folder, n))
    stats = {rel: os.stat(src) for rel, src in plan.items()}
    total = sum(st.st_size for st in stats.values()) or 1
    done = last = linked = copied = 0
    for rel, src in plan.items():
        t = os.path.join(top, rel)
        st = stats[rel]
        try:
            ts = os.stat(t)
        except OSError:
            ts = None
        if ts is None or not (os.path.samestat(st, ts) or (ts.st_size == st.st_size and ts.st_mtime >= st.st_mtime - 2)):
            os.makedirs(os.path.dirname(t), exist_ok=True)
            if ts is not None:
                os.remove(t)
            try:
                if not link:
                    raise OSError("copy mode")
                os.link(src, t)
                linked += 1
            except OSError:
                shutil.copyfile(src, t + ".part")
                os.replace(t + ".part", t)
                try:
                    shutil.copystat(src, t)
                except OSError:
                    pass
                copied += 1
        done += st.st_size
        if done - last >= (256 << 20) or done == total:
            last = done
            progress("layer", done / total)
    say("romfs: %d files, the add-on's over the game's (%d linked, %d copied, the rest kept)" % (len(plan), linked, copied))
    progress("layer", 1.0)


def check_space(out, pairs, extra=0):
    """Stops before the long steps when copying the game's files would not fit: [(source, its place in the folder)], and extra
    bytes more (the romfs layer_romfs makes)"""
    need = extra + sum(size for src, dst in pairs for _, _, size in copy_plan(src, dst))
    free = free_bytes(out)
    if need + (1 << 30) > free:
        fail("Copying your game's files into %s needs about %.1f GB, and %.1f GB are free on that drive. Choose a folder on "
             "a drive with room, or keep the files where they are." % (out, need / 1e9, free / 1e9))
    say("copying the game's files will take about %.1f GB" % (need / 1e9))


def copy_game_files(out, pairs, phase="files"):
    """romfs and dlc as real folders in the game folder (a junction of an earlier build goes first: only the link, never what
    it points at), copied from where the dump is. Big files go through a .part file, so a stop leaves none half made"""
    for src, dst in pairs:
        if os.path.lexists(dst) and is_link(dst):
            (os.unlink if LINUX else os.rmdir)(dst)
        os.makedirs(lp(dst), exist_ok=True)
        for base, _, names in os.walk(lp(dst)):   # (a copy stopped before: its half-made files go)
            for n in names:
                if n.endswith(".part"):
                    os.remove(os.path.join(base, n))
    plan = [(pair, item) for pair in pairs for item in copy_plan(*pair)]
    total = sum(item[2] for _, item in plan) or 1
    done, last = 0, 0
    for _, (f, t, size) in plan:
        os.makedirs(os.path.dirname(t), exist_ok=True)
        shutil.copyfile(f, t + ".part")
        os.replace(t + ".part", t)
        try:
            shutil.copystat(f, t)
        except OSError:
            pass
        done += size
        if done - last >= (64 << 20) or done == total:
            last = done
            progress(phase, done / total)
            say("copied %.1f of %.1f GB" % (done / 1e9, total / 1e9))
    progress("files", 1.0)


def junction(link, target):
    """A directory junction (no administrator needed): the game folder reads the player's dump where it is"""
    if LINUX:
        if os.path.islink(link):
            os.unlink(link)
        elif os.path.lexists(link):
            return False
        os.symlink(target, link, target_is_directory=True)
        return True
    if os.path.lexists(link):
        if os.path.islink(link) or os.path.isjunction(link):
            os.rmdir(link)   # (a junction of an earlier build: only the link goes, never what it points at)
        else:
            return False
    import _winapi

    try:
        _winapi.CreateJunction(os.path.abspath(target), os.path.abspath(link))
    except OSError:
        return False
    return True


def copy_renhdrum(out, tools, build_dir):
    """Bundle the platform's rumble library. If absent, the game keeps its plain rumble fallback."""
    name = "renhdrum.so" if LINUX else "renhdrum.dll"
    for folder in dict.fromkeys((os.path.join(tools, "third_party", "renhdrum"),
                                 os.path.join(ROOT, "third_party", "renhdrum"), build_dir)):
        source = os.path.join(folder, name)
        dest = os.path.join(out, name)
        if os.path.isfile(source):
            if not os.path.isfile(dest) or not os.path.samefile(source, dest):
                shutil.copy2(source, dest)
            return True
    return False


def assemble(out, work, tools, dlc, romfs, exefs, files="link", layered=False, direct=None):
    os.makedirs(out, exist_ok=True)
    build_dir = os.path.join(work, "sa", "build")
    image = os.path.join(work, "sa", "image", "image.bin")
    for name, src in ((EXE, os.path.join(build_dir, EXE)), (VK, os.path.join(build_dir, VK)), ("image.bin", image)):
        if not os.path.isfile(src):
            fail("The build did not make %s." % name)
        # The Linux loader maps wonder_vk.dll to wonder_vk.so beside the executable.
        dest = {EXE: "wonder", VK: "wonder_vk.so"}.get(name, name) if LINUX else name
        shutil.copy2(src, os.path.join(out, dest))
    if LINUX:
        shutil.copy2(os.path.join(build_dir, "libSDL2-2.0.so.0"), out)
        icon = os.path.join(ROOT, "builder", "setup", "wonder.bmp")
        if os.path.isfile(icon):
            shutil.copy2(icon, os.path.join(out, "wondershot.bmp"))
    third = os.path.join(tools, "third_party")
    for sub, names in (("sdl2", ("SDL2.dll", "SDL3.dll")),):
        for n in names:
            p = os.path.join(third, sub, n)
            if os.path.isfile(p):
                shutil.copy2(p, os.path.join(out, n))
    # Prefer the Builder's matching library over a stale copy in the compilation workspace.
    copy_renhdrum(out, tools, build_dir)
    # the game's files: read where they are (a junction), or already copied into the folder (files == "copy")
    stamp = os.path.join(out, "wondershot_version.txt")
    copied_before = layered_before = False
    try:
        with open(stamp, encoding="utf-8") as f:
            words = f.read().split()
            copied_before, layered_before = "files=copy" in words, "romfs=layered" in words
    except OSError:
        pass
    for index in ("wondershot_romfs.idx", "wondershot_dlc.idx"):   # (the game reads an index before a folder)
        if not direct:
            remove_file(os.path.join(out, index))
    if direct:
        for name in ("romfs", "dlc"):
            folder = os.path.join(out, name)
            if os.path.lexists(folder) and is_link(folder):
                (os.unlink if LINUX else os.rmdir)(folder)   # (only the link goes, never what it points at)
            elif os.path.isdir(folder) and (copied_before or (layered_before and name == "romfs")):
                say("the copy of the game's %s is removed: the game reads your .nup now" % name)
                shutil.rmtree(lp(folder))
            elif os.path.isdir(folder):
                say("%s is not used any more (the game reads your .nup); it was left as it is" % folder)
        direct.write(out)
    for name, target in (("romfs", romfs), ("dlc", dlc)):
        if direct or files == "copy" or (layered and name == "romfs"):   # (the layered romfs is a real folder made by layer_romfs)
            continue
        link = os.path.join(out, name)
        ours = copied_before or (layered_before and name == "romfs")
        if ours and os.path.isdir(link) and not is_link(link):   # (our own copy of an earlier build: now to be linked)
            say("the copy of the game's %s is removed: the folder reads your dump in place now" % name)
            shutil.rmtree(lp(link))
        if target is None:
            continue
        if not junction(link, target):
            fail("%s could not be linked to %s. Is %s already something else?" % (link, target, link))
    # the button icons' font, drawn here (nx2/wonder_prompt_font.py) from Windows' own Segoe UI for the letters
    prompts = os.path.join(out, "prompts")
    os.makedirs(prompts, exist_ok=True)
    font = ["--base", os.path.join(ROOT, "third_party", "fonts", "libertinus", "LibertinusSans-Bold.ttf")] if LINUX else []
    r = subprocess.run(PY + [os.path.join(HERE, "wonder_prompt_font.py"), "--out", os.path.join(prompts, "wonder_ext.ttf")] + font,
                       capture_output=True, text=True, cwd=ROOT, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    if r.returncode != 0:
        say("the button icons' font could not be made (%s): the game shows ? for its buttons" % (r.stderr.strip().splitlines() or ["?"])[-1])
    for folder in ("cache", "logs", "user", "shader_overrides"):
        os.makedirs(os.path.join(out, folder), exist_ok=True)
    # what the builder app reads to say this folder is Wondershot, which release built it, and which game to build again from
    with open(os.path.join(out, "wondershot_version.txt"), "w", encoding="utf-8") as f:
        f.write("version=%s\nbuilt=%s\ngame=%s\nfiles=%s\n" % (installed_version(tools), time.strftime("%Y-%m-%d %H:%M"),
                                                                 direct.stored_path(out) if direct else GAME_PATH[0], files))
        if layered:
            f.write("romfs=layered\n")


# ---- HDR: the game's tone mapper and final copy, edited on the player's PC (scripts/renodx_wonder_sw2.py) ----
# The two fragment programs the HDR replaces. Their SPIR-V is the game's own (translated by the renderer), so it is made here,
# from the player's game: the folder's wonder.exe runs once with RX_VK_DUMP_FRAG (vk_shader.cpp frag_override) until the
# title has drawn both, the script edits them into shader_overrides/hdr/, and the dumps are deleted. Nothing of it is shipped.
HDR_PROGRAMS = ("9c39b1dd1e1bad88", "b7914ae65792d0c8")   # (the tone mapper, the final copy: both drawn on the title)
HDR_WAIT = 240   # (seconds the game may take to draw both: the first start translates every shader it meets)
# The shader tools the edit needs, instead of the Vulkan SDK: glslang's own Windows release, and SPIRV-Cross (no Windows
# release of its own) compiled here from its sources with llvm-mingw. (name, sha256, size, urls), each checked as tools.lock's
GLSLANG = ("glslang 16.6.0", "82bf434e69b9bb4829de7e2b4bc2c5e7a7861e53d66cf75e5cc70f5f694a8d9b", 13734779,
           ["https://github.com/KhronosGroup/glslang/releases/download/16.6.0/glslang-16.6.0-windows-x86_64-release.zip"])
SPIRV_CROSS = ("SPIRV-Cross vulkan-sdk-1.4.341.0", "da2a75f72140caf4cccd6370cb6b25d09004f8cd2e6cda1abdfc4b2011f387a0", 4363752,
               ["https://github.com/KhronosGroup/SPIRV-Cross/archive/refs/tags/vulkan-sdk-1.4.341.0.zip"])
SPIRV_CROSS_SOURCES = ("main", "spirv_cfg", "spirv_cpp", "spirv_cross", "spirv_cross_parsed_ir", "spirv_cross_util", "spirv_glsl",
                       "spirv_hlsl", "spirv_msl", "spirv_parser", "spirv_reflect")


class HdrSkipped(Exception):
    pass


def ensure_shader_tools(tools):
    """Use the packaged Linux tools or prepare the Windows shader tool cache."""
    d = os.path.join(tools, "shader-tools")
    if LINUX:
        for name in ("glslang", "spirv-cross"):
            if not os.access(os.path.join(d, name), os.X_OK):
                raise HdrSkipped("missing Linux shader tool " + name)
        progress("hdr", 0.25)
        return d
    os.makedirs(d, exist_ok=True)
    glslang, cross = os.path.join(d, "glslang.exe"), os.path.join(d, "spirv-cross.exe")
    if not os.path.isfile(glslang):
        say("fetching %s" % GLSLANG[0])
        z = os.path.join(d, "glslang.download.zip")
        download(GLSLANG[3], GLSLANG[1], GLSLANG[2], z, lambda f: progress("hdr", 0.15 * f))
        with zipfile.ZipFile(z) as zz, open(glslang + ".part", "wb") as f:
            f.write(zz.read("bin/glslang.exe"))
        os.replace(glslang + ".part", glslang)
        os.remove(z)
    if not os.path.isfile(cross):
        say("fetching and compiling %s" % SPIRV_CROSS[0])
        z = os.path.join(d, "spirv-cross.download.zip")
        download(SPIRV_CROSS[3], SPIRV_CROSS[1], SPIRV_CROSS[2], z, lambda f: progress("hdr", 0.15 + 0.05 * f))
        sources = [name + ".cpp" for name in SPIRV_CROSS_SOURCES]
        licenses = ("LICENSE", "LICENSES")
        with tempfile.TemporaryDirectory(prefix="sc-", dir=d) as src:
            # Only extract the CLI sources and their headers. The archive's
            # versioned folder and nested test fixtures can exceed MAX_PATH.
            with zipfile.ZipFile(z) as archive:
                for member in archive.infolist():
                    parts = member.filename.split("/")
                    if len(parts) != 2 or member.is_dir():
                        continue
                    name = parts[1]
                    if name not in sources and name not in licenses and not name.endswith((".h", ".hpp")):
                        continue
                    with archive.open(member) as packed, open(lp(os.path.join(src, name)), "wb") as unpacked:
                        shutil.copyfileobj(packed, unpacked)
            os.remove(z)
            cxx = os.path.abspath(os.path.join(tools, "llvm-mingw", "bin", "clang++.exe"))
            r = subprocess.run([cxx, "-std=c++17", "-O1", "-static", "-o", "spirv-cross.exe"] + sources,
                               cwd=src, capture_output=True, text=True,
                               creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            if r.returncode != 0:
                raise HdrSkipped("SPIRV-Cross did not compile: %s" % (r.stderr.strip().splitlines() or ["?"])[-1])
            for lic in licenses:
                p = os.path.join(src, lic)
                if os.path.isfile(lp(p)):
                    shutil.copyfile(lp(p), lp(os.path.join(d, "SPIRV-Cross-" + lic + ".txt")))
            os.replace(lp(os.path.join(src, "spirv-cross.exe")), lp(cross))
    progress("hdr", 0.25)
    return d


def dump_hdr_programs(out, dumps):
    """Capture the two fragment programs from one local run of the installed game."""
    for p in dumps.values():
        if os.path.exists(p):
            os.remove(p)
    # (a folder played before has its programs in cache/, and a program read from there is not translated, so not dumped: the
    # cache waits beside the folder for the run, and comes back after it)
    cache, aside = os.path.join(out, "cache"), os.path.join(out, "cache.hdr-aside")
    moved = not LINUX and prepare_title is None and os.path.isdir(cache) and any(n != "prompts" for n in os.listdir(cache))
    if moved:
        if os.path.lexists(aside):
            raise HdrSkipped("an earlier cache.hdr-aside folder needs restoring first")
        os.rename(cache, aside)
        os.makedirs(cache)
    env = dict(os.environ)
    env["RX_VK_DUMP_FRAG"] = ",".join(HDR_PROGRAMS)
    env["HOS_WONDER_HDR_BUILD"] = "1"
    # This short title capture must not try to prepare the entire shader seed, particularly on a rebuild.
    env["RX_VK_PRECOMPILE"] = "0"
    if prepare_title is not None:
        env["RECOMPLAUNCHER"] = "1"
        env["HOS_HEADLESS"] = "1"
    if LINUX or prepare_title is not None:
        # The setup process may be cancelled with its children. Leave the player's cache in place.
        env.update(RX_VK_NO_PROGRAM_CACHE="1", RX_VK_PCACHE_LOAD="0", LONGSHOT_NO_UPDATE_CHECK="1")
        for key in ("APPDIR", "APPIMAGE", "ARGV0", "OWD", "LONGSHOT_TOOLS", "WONDERSHOT_TOOLS"):
            env.pop(key, None)
    log = os.path.join(out, "logs", "hdr_dump.log")
    os.makedirs(os.path.dirname(log), exist_ok=True)
    try:
        with open(log, "w", encoding="utf-8", errors="replace") as lf:
            p = subprocess.Popen([os.path.join(out, "wonder" if LINUX else EXE)], cwd=out, env=env, stdout=lf, stderr=subprocess.STDOUT)
            t0 = time.time()
            try:
                while True:
                    got = [path for path in dumps.values() if os.path.isfile(path)]
                    progress("hdr", 0.25 + 0.6 * min(1.0, (len(got) + (time.time() - t0) / HDR_WAIT) / (len(HDR_PROGRAMS) + 1)))
                    if len(got) == len(HDR_PROGRAMS):
                        time.sleep(1)   # (the second file's last words written)
                        break
                    if p.poll() is not None:
                        raise HdrSkipped("the game closed before it drew its title (exit code %s, see logs/hdr_dump.log)" % p.returncode)
                    if time.time() - t0 > HDR_WAIT:
                        raise HdrSkipped("the game did not draw its title within %d s (see logs/hdr_dump.log)" % HDR_WAIT)
                    time.sleep(0.5)
            finally:
                if p.poll() is None:   # (this run only: its own process tree, by its id)
                    if LINUX:
                        p.terminate()
                        try:
                            p.wait(5)
                        except subprocess.TimeoutExpired:
                            p.kill()
                    else:
                        try:
                            subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True,
                                           creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0), timeout=5)
                        except (OSError, subprocess.TimeoutExpired):
                            pass
                        # Process-tree enumeration can stall even after the capture process exits.
                        if p.poll() is None:
                            p.kill()
                    p.wait(30)
    finally:
        if moved:
            time.sleep(1)
            shutil.rmtree(cache, ignore_errors=True)
            os.rename(aside, cache)


def make_wide_ui(out):
    """wide_ui/ for 21:9 and 32:9 screens, from the folder's own layouts; a failure leaves the 16:9 UI in the middle"""
    r = subprocess.run(PY + [os.path.join(HERE, "wonder_wide_ui.py"), "--game", out], cwd=ROOT, capture_output=True,
                       text=True, encoding="utf-8", errors="replace",
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    for line in r.stdout.splitlines():
        say(line)
    if r.returncode != 0:
        shutil.rmtree(os.path.join(out, "wide_ui"), ignore_errors=True)
        say("The ultrawide UI was not made: %s" % ((r.stderr or r.stdout).strip().splitlines() or ["?"])[-1])


def make_hdr(out, tools):
    """shader_overrides/hdr/ for the folder; a failure leaves the game as it is (HDR off works, HDR on is the game's own SDR)"""
    stage("hdr", "Making the HDR shaders" if prepare_title is not None
          else "Making the HDR shaders (the game opens for a moment)")
    dumps = {}
    try:
        shader_tools = ensure_shader_tools(tools)
        dumps = {k: os.path.join(out, k + ".frag.spv") for k in HDR_PROGRAMS}
        dump_hdr_programs(out, dumps)
        env = dict(os.environ)
        env["RENODX_TOOLS"] = shader_tools
        # A failed second conversion must not leave a newly encoded scene with an old decoder.
        with tempfile.TemporaryDirectory(prefix=".hdr-", dir=out) as staging:
            r = subprocess.run(PY + [os.path.join(ROOT, "scripts", "renodx_wonder_sw2.py"), "--dump", dumps[HDR_PROGRAMS[0]],
                                     "--copy-dump", dumps[HDR_PROGRAMS[1]], "--game", staging],
                               cwd=ROOT, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace",
                               creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            if r.returncode != 0:
                raise HdrSkipped("the HDR edit stopped: %s" % ((r.stderr or r.stdout).strip().splitlines() or ["?"])[-1])
            dest = os.path.join(out, "shader_overrides", "hdr")
            os.makedirs(dest, exist_ok=True)
            for k in HDR_PROGRAMS:
                name = k + ".frag.spv"
                os.replace(os.path.join(staging, "shader_overrides", "hdr", name), os.path.join(dest, name))
        say("HDR shaders made: shader_overrides/hdr")
    except (HdrSkipped, OSError, zipfile.BadZipFile, subprocess.TimeoutExpired) as why:
        say("@@warn", "The game build is complete. The HDR shaders could not be made (%s). Press Build again to retry." % why)
    finally:
        for p in dumps.values():   # (the game's own code: not left lying in the folder)
            if os.path.exists(p):
                os.remove(p)
    progress("hdr", 1.0)


def make_shaders(out):
    """Generate a local seed from the installed dump, then prepare it on this PC without opening the game."""
    from pathlib import Path

    sys.path.insert(0, HERE)  # The packaged builders invoke this script with Python -I.
    import make_game

    seed = Path(out, "longshot_shaders.bin")
    exe = Path(out, "wonder" if LINUX else EXE)

    def invoke(cmd, phase, env=None):
        done = False

        def show(line):
            nonlocal done
            done |= line == "@@done shaders"
            if line.startswith("@@progress "):
                try:
                    progress(phase, float(line.split()[1]))
                except (IndexError, ValueError):
                    pass
                return None
            return line[2:] if line.startswith("@@") else line

        code = make_game.run(cmd, cwd=out, check=False, show=show, base=make_game.game_env(),
                             env=env, silence=make_game.PREPARE_SILENCE)
        return code, done

    stage("shader-census", "Reading the game's shader programs")
    try:
        # Keep a partial seed away from the renderer; a scan of a new dump must not leave an old seed
        # active on failure. The file contains shader code from the player's dump, never a release asset.
        seed.unlink(missing_ok=True)
        with tempfile.TemporaryDirectory(prefix=".shader-census-", dir=out) as work:
            pending = Path(work, seed.name)
            code, _ = invoke([*PY, os.path.join(HERE, "shader_census.py"), "--wonder-game", out,
                           "--out", str(pending)], "shader-census")
            if code != 0 or not pending.is_file():
                say("Shader precompile skipped: could not read the game's shader programs.")
                return False
            pending.replace(seed)
        stage("shaders", "Preparing shaders for this GPU")
        code, done = invoke([str(exe), "--prepare-shaders", "--compile-shaders", "most"],
                            "shaders", {"LONGSHOT_NO_UPDATE_CHECK": "1"})
        # The renderer can exit successfully after work that doesn't touch the seed. Its prepared
        # stamp must belong to this invocation (it is also renewed when this seed was already prepared).
        stamp = seed.with_name("cache") / "longshot_prepared.bin"
        if (code != 0 or not done or not stamp.is_file() or
                stamp.stat().st_mtime_ns < seed.stat().st_mtime_ns):
            say("Shader precompile did not finish on this GPU; the game can still compile shaders when it runs.")
            return False
        progress("shaders", 1.0)
        return True
    except OSError as error:
        say("Shader precompile skipped:", error)
        return False


def default_tools():
    """The tools beside this script's package, or the builder's own folder in the player's profile"""
    own = os.path.join(ROOT, "python")
    if os.path.isdir(own):
        return ROOT
    return os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")), "WondershotBuilder", "tools")


def playable(out):
    names = ("wonder", "wonder_vk.so", "libSDL2-2.0.so.0") if LINUX else (EXE, VK)
    return ((os.path.isdir(os.path.join(out, "romfs")) or os.path.isfile(os.path.join(out, "wondershot_romfs.idx")))
            and all(os.path.isfile(os.path.join(out, n)) for n in (*names, "image.bin")))


def stamp_game_line(out, stored):
    """wondershot_version.txt's game= line made to say stored (the .nup as the indexes now name it); the other lines as they were"""
    path = os.path.join(out, "wondershot_version.txt")
    try:
        with open(path, encoding="utf-8", newline="") as f:
            lines = f.read().splitlines()
    except OSError:
        return
    lines = ["game=" + stored if line.startswith("game=") else line for line in lines]
    part = path + ".part"
    with open(part, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    os.replace(part, path)


def relink(out, game=None, check_only=False):
    """A direct-read folder's indexes made to name its .nup again, after the folder or the .nup moved. The .nup is the one given
    (--game) or the only file inside the folder that is the .nup the indexes were made from (the same size and the same TOC
    hash, which holds every file's SHA-256: a name alone proves nothing). Nothing is built, extracted or copied."""
    nup = nup_tools()
    out = os.path.abspath(out)
    names = [n for n in (nup.ROMFS_INDEX, nup.DLC_INDEX) if os.path.isfile(os.path.join(out, n))]
    if nup.ROMFS_INDEX not in names:
        fail("%s does not read its game files from a .nup (it has no %s), so there is nothing to link." % (out, nup.ROMFS_INDEX))
    try:
        heads = [nup.read_index_head(os.path.join(out, n)) for n in names]
    except nup.BadIndex as error:
        fail("%s. Build the game again in the Wondershot Builder." % error)
    stored, size, toc = heads[0]
    if any(h[1:] != (size, toc) for h in heads):
        fail("The game files indexes in %s were not made from one .nup. Build the game again in the Wondershot Builder." % out)
    here = nup.index_nup_file(os.path.join(out, names[0]), stored)
    if game:
        game = os.path.abspath(game)
        if not os.path.isfile(game):
            fail("%s is not a file." % game)
        if not nup.nup_matches(game, size, toc):
            fail("%s is not the .nup this game folder was built from (another size or other contents). To build from it, "
                 "use Rebuild." % game)
    else:
        if all(h[0] == stored for h in heads) and nup.nup_matches(here, size, toc):
            if not check_only:
                stamp_game_line(out, stored)   # (the game itself names a .nup it found again, in the indexes: the stamp follows)
            say("@@relink ok %s is linked already: %s" % (out, here))
            return
        found, complete = nup.find_nups(out, size, toc)
        if not complete:
            fail("There are too many files in %s to look through for your .nup. Choose the .nup yourself." % out)
        if not found:
            fail("The .nup this game was built from is not inside %s, and was not at %s. Choose it, and Wondershot will "
                 "link to it without building again." % (out, here))
        if len(found) > 1:
            fail("More than one copy of the .nup this game was built from is inside %s, so none is picked for you. Choose the one "
                 "to use.\nThe copies:\n%s" % (out, "\n".join(found)))
        game = found[0]
    if check_only:
        say("@@relink ok %s is the .nup this game folder was built from" % game)
        return
    for n in names:
        nup.relink_index(os.path.join(out, n), game)
    now = nup.index_nup_path(game, out)
    stamp_game_line(out, now)
    say("@@relink ok the game now reads its files from %s" % game)


def prepare(game, out, work, tools, jobs):
    """Keep a dump in the build cache so launcher updates can rebuild without the original."""
    from pathlib import Path

    marker = Path(out, "launcher-build-complete")
    source_file = Path(work, "launcher-dump.txt")
    version = installed_version(tools)
    old = read_version(source_file)
    saved = Path(work, old) if re.fullmatch(r"(?:dump-[0-9a-f]{24}|dump|launcher-source)", old) else None
    if not game and marker.is_file() and playable(out) and read_version(marker) == version:
        say("progress 1 Already built")
        return
    marker.unlink(missing_ok=True)
    if game:
        src = os.path.normcase(os.path.realpath(game))
        for folder in (out, work):
            dest = os.path.normcase(os.path.realpath(folder))
            if src == dest or src.startswith(dest + os.sep) or dest.startswith(src + os.sep):
                fail("Keep the dump, output and build cache in separate folders.")
        if os.path.isdir(game):
            exefs, romfs, dlc = dump_folders(game)
            if not exefs or not romfs:
                fail("Choose the folder containing exefs and romfs.")
            saved = Path(work, "launcher-source")
            # A selected folder can replace the earlier dump. Clear the private cache first so
            # files absent from the replacement (including DLC) can't affect the new build.
            if saved.exists():
                if old == saved.name:
                    source_file.unlink(missing_ok=True)
                shutil.rmtree(lp(saved))
            paths = ((exefs, "exefs"), (romfs, "romfs"), (dlc, "dlc/romfs"))
            pairs = [(p, str(saved / name)) for p, name in paths if p]
            stage("keep", "Keeping a local copy for future updates")
            check_space(saved, pairs)
            copy_game_files(saved, pairs, phase="keep")
        else:
            saved = Path(nup_dump(game, work))
    elif saved is None or not saved.is_dir():
        fail("The cached game files are missing. Pick your original dump again.")
    build(str(saved), out, work, tools, jobs, files="copy")
    for path, value in ((source_file, saved.name), (marker, version)):
        pending = path.with_suffix(".part")
        pending.write_text(value + "\n", encoding="utf-8")
        pending.replace(path)
    stage("finish", "All set")


def keep_alpha62_marker(out, portable):
    """v0.1.1-alpha.62's Builder passes --portable or --no-portable and offers a rebuild unless this file agrees. The game
    reads neither: every install keeps its shaders in its own folder."""
    marker = os.path.join(out, "wondershot_portable.txt")
    if portable:
        with open(marker, "w", encoding="utf-8", newline="\n") as f:
            f.write("For the v0.1.1-alpha.62 Builder app. The game does not read this file.\n")
    elif portable is not None and os.path.isfile(marker):
        os.remove(marker)


def main():
    global prepare_title
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--game")
    ap.add_argument("--out")
    ap.add_argument("--work", help="build workspace (defaults to build-workspace inside --out)")
    ap.add_argument("--tools")
    ap.add_argument("--jobs", type=int, default=0)
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--prepare", action="store_true", help="Build with RecompLauncher progress")
    mode.add_argument("--play", action="store_true", help="Run the built game in --out")
    mode.add_argument("--shaders-only", action="store_true", help="Prepare shaders for an already built game in --out")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--relink", action="store_true", help="a direct-read folder whose .nup moved: name it again, build nothing")
    ap.add_argument("--check-relink", action="store_true", help="only say whether --relink would work")
    ap.add_argument("--check-update", action="store_true")
    ap.add_argument("--update-builder")
    ap.add_argument("--game-files", choices=("link", "copy", "direct"), default="link",
                    help="link: the game folder reads the dump where it is; copy: romfs and dlc are copied into the folder; "
                         "direct (.nup only): the game reads its files from the .nup, nothing is unpacked")
    ap.add_argument("--portable", action=argparse.BooleanOptionalAction, help=argparse.SUPPRESS)
    ap.add_argument("--hdr-only", action="store_true", help="only make shader_overrides/hdr for the --out folder (built already)")
    ap.add_argument("--update-to")
    ap.add_argument("--update-url")
    a = ap.parse_args()
    prepare_title = "Starting the build" if a.prepare else None
    tools = a.tools or os.environ.get("WONDERSHOT_TOOLS") or default_tools()
    work = a.work or (os.path.join(a.out, "build-workspace") if a.out else None)
    if a.shaders_only:
        if not a.out or not playable(a.out):
            fail("--shaders-only needs --out: a folder Wondershot was built into.")
        return 0 if make_shaders(os.path.abspath(a.out)) else 1
    if a.play:
        if not a.out:
            fail("--play requires --out.")
        out = os.path.abspath(a.out)
        exe = os.path.join(out, "wonder" if LINUX else EXE)
        if not playable(out):
            fail("No complete Wondershot build in %s. Run setup first." % out)
        env = dict(os.environ, LONGSHOT_NO_UPDATE_CHECK="1", RECOMPLAUNCHER="1")
        for key in ("APPDIR", "APPIMAGE", "ARGV0", "OWD", "LONGSHOT_TOOLS", "WONDERSHOT_TOOLS"):
            env.pop(key, None)
        if LINUX:
            os.chdir(out)
            os.execve(exe, [exe], env)
        return subprocess.call([exe], cwd=out, env=env)
    if a.prepare:
        if not a.out:
            fail("--prepare requires --out.")
        prepare(a.game, os.path.abspath(a.out), os.path.abspath(work), os.path.abspath(tools),
                a.jobs or min(4, os.cpu_count() or 1))
        return 0
    if os.environ.get("RECOMPLAUNCHER") == "1" and (a.check_update or a.update_builder or a.update_to):
        fail("RecompLauncher manages updates for this installation.")
    if a.check_update:
        check_update(tools)
        return 0
    if a.update_builder:
        try:
            install_builder(os.path.abspath(tools), a.update_builder)
        except (OSError, ValueError, zipfile.BadZipFile) as error:
            fail("The Builder update could not be installed: %s" % error)
        return 0
    if a.relink or a.check_relink:
        if not a.out:
            fail("--relink needs --out: the game folder.")
        relink(a.out, a.game, check_only=a.check_relink)
        return 0
    if a.hdr_only:
        if not a.out or not os.path.isfile(os.path.join(a.out, "wonder" if LINUX else EXE)):
            fail("--hdr-only needs --out: a folder Wondershot was built into.")
        make_hdr(os.path.abspath(a.out), os.path.abspath(tools))
        return 0
    if not a.game:
        fail("--game is missing.")
    game = os.path.abspath(a.game)
    if a.check:
        check(game, work, tools)
        return 0
    if not a.out:
        fail("--out is missing.")
    jobs = a.jobs or max(1, (os.cpu_count() or 4) - 1)
    update = (a.update_to, a.update_url) if a.update_to and a.update_url else None
    build(game, os.path.abspath(a.out), os.path.abspath(work), os.path.abspath(tools), jobs, update, a.game_files)
    keep_alpha62_marker(os.path.abspath(a.out), a.portable)
    return 0


def guarded():
    """main(), with a crash said as an @@error: its traceback is in the log, and the app shows its last lines, not a bare exit code"""
    try:
        return main()
    except (SystemExit, KeyboardInterrupt):
        raise
    except BaseException as error:   # noqa: BLE001 (anything: the player gets the words, the log gets the traceback)
        import traceback
        text = traceback.format_exc()
        print(text, file=sys.stderr, flush=True)
        hint = " The PC ran out of memory: close other programs and build again." if isinstance(error, MemoryError) else ""
        say("@@error", "The build hit an unexpected problem: %s: %s.%s The last lines of the log:\n%s"
            % (type(error).__name__, error, hint, "\n".join(text.strip().splitlines()[-8:])))
        return 1


if __name__ == "__main__":
    sys.exit(guarded())
