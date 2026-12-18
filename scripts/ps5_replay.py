#!/usr/bin/env python3
"""Input recordings for the PS5 build (host/nn_hid.c, HOS_INPUT_RECORD / HOS_INPUT_REPLAY): make them, read them, put them on
the console and take them off it, and switch the env lines that record or replay.

The console side goes through the PS5Upload engine's HTTP API (loopback on the Windows machine it runs on; from WSL this
script calls Windows' curl.exe to reach it). The game is never stopped or started here: restart it yourself (or with the
ps5upload tools) after changing the env lines.

  ps5_replay.py info FILE.rec                    length, records, size
  ps5_replay.py decode FILE.rec [-o FILE.txt]    the records as text
  ps5_replay.py encode FILE.txt -o FILE.rec      text (decode's, or hand written) to a recording
  ps5_replay.py synth -o FILE.rec [--txt F.txt]  a synthetic run: L+R at the boot controller screen, through the title
                                                 and menus with A, then running right and jumping (--seconds, default 60)
  ps5_replay.py diff A.rec B.rec                 the first frame where two recordings give the game different input
  ps5_replay.py push FILE.rec [--name N]         upload to <app>/replays/N (default: the file's name)
  ps5_replay.py pull [NAME] [-o FILE]            download <app>/replays/NAME (default input.rec)
  ps5_replay.py record [NAME]                    env: HOS_INPUT_RECORD=/app0/replays/NAME (default input.rec)
  ps5_replay.py replay NAME [--clock reads] [--no-takeover] [--record NAME2] [--extra KEY=VALUE ...]
                                                 env: HOS_INPUT_REPLAY=/app0/replays/NAME (and a recording of the replay)
  ps5_replay.py off                              env: no record or replay lines
  ps5_replay.py restore-save [--from DIR] [--check]
                                                 the save as it was when the recording was made (default: the backup in
                                                 /data/homebrew/PPSA99201_save_backup_replaytest), written over
                                                 user/save file by file and read back; only with the game stopped.
                                                 --check: say which files differ, write nothing
  ps5_replay.py env                              print longshot_env.txt
  ps5_replay.py log [--grep hid:]                the game log's lines (default: the record/replay ones)
  ps5_replay.py frames [CSV ...] [--pull]        summary of longshot_frames.csv (--pull: the console's, kept as --save)

Text format, one line per change of state (a line holds until the next):
  <time> <buttons> [lx ly rx ry]      # comment
  time: f<frame> (native presents, 60 a second) or seconds (12.5); buttons: A+B+RIGHT..., "-" none, or 0x hex;
  sticks: -32767..32767 (up and right positive), 0 when left out.
"""
from __future__ import annotations

import argparse
import base64
import json
import os
import shutil
import statistics
import struct
import subprocess
import sys
import urllib.parse
import urllib.request
from pathlib import Path

CONSOLE = os.environ.get("PS5_ADDR", "ps5.local")
ENGINE = os.environ.get("PS5UPLOAD_URL", "http://127.0.0.1:19113")
APP_DIR = "/data/homebrew/PPSA99201"   # (/app0 at runtime)
APP0 = "/app0"
ENV_FILE = f"{APP_DIR}/longshot_env.txt"
LOG_FILE = f"{APP_DIR}/logs/wonders_ps5.log"
FRAMES_FILE = f"{APP_DIR}/logs/longshot_frames.csv"
REPLAY_DIR = "replays"
SAVE_DIR = f"{APP_DIR}/user/save"
SAVE_BACKUP = "/data/homebrew/PPSA99201_save_backup_replaytest"
SAVE_FILES = ("game_account.sav", "game_data.sav", "game_sub_data.sav", "option_data.sav")
ENV_KEYS = ("HOS_INPUT_RECORD", "HOS_INPUT_REPLAY", "HOS_INPUT_REPLAY_CLOCK", "HOS_INPUT_REPLAY_TAKEOVER")
ENV_MARK = "# input record/replay (scripts/ps5_replay.py)"

MAGIC = b"HOSIREC1"
BUTTONS = ["A", "B", "X", "Y", "LS", "RS", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN"]
RATE = 60


# ---- the format (host/nn_hid.c irec_*) ----
def _varint(v: int) -> bytes:
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        out.append(b | (0x80 if v else 0))
        if not v:
            return bytes(out)


def _zz(v: int) -> int:
    return (v << 1) ^ (v >> 63)   # (Python's ints: -1 >> 63 is -1)


def _unzz(v: int) -> int:
    return (v >> 1) ^ -(v & 1)


def read_rec(data: bytes) -> tuple[dict, list[tuple[int, int, int, tuple[int, int, int, int]]]]:
    """(header, [(frame, read, buttons, (lx, ly, rx, ry))...]) as the game reads it: records cut short at the end are left out"""
    if len(data) < 24 or data[:8] != MAGIC:
        raise SystemExit("not an input recording (no HOSIREC1 header)")
    version, rate, origin = struct.unpack_from("<IIq", data, 8)
    head = {"version": version, "rate": rate, "origin_present": origin}
    recs = []
    at, frame, read, buttons, stick = 24, 0, 0, 0, [0, 0, 0, 0]

    def get():
        nonlocal at
        r = shift = 0
        while at < len(data):
            b = data[at]
            at += 1
            r |= (b & 0x7F) << shift
            if not b & 0x80:
                return r
            shift += 7
        raise EOFError

    while at < len(data):
        try:
            df, dr = get(), get()
            if at >= len(data):
                break
            mask = data[at]
            at += 1
            nb, ns = buttons, list(stick)
            if mask & 1:
                nb = get()
            for k in range(4):
                if mask >> (1 + k) & 1:
                    ns[k] = _unzz(get())
        except EOFError:
            break
        frame, read, buttons, stick = frame + df, read + dr, nb, ns
        recs.append((frame, read, buttons, tuple(stick)))
    return head, recs


def write_rec(states: list[tuple[int, int, int, tuple[int, int, int, int]]], origin: int = 0) -> bytes:
    """states: (frame, read, buttons, sticks), frames rising; a record per change and one at least every 60 frames"""
    out = bytearray(MAGIC + struct.pack("<IIq", 1, RATE, origin))
    last = None
    lf = lr = 0
    for frame, read, buttons, stick in states:
        mask = 0
        if last is None or buttons != last[0]:
            mask |= 1
        for k in range(4):
            if last is None or stick[k] != last[1][k]:
                mask |= 2 << k
        if not mask and frame - lf < 60:
            continue
        rec = _varint(frame - lf) + _varint(max(0, read - lr)) + bytes([mask])
        if mask & 1:
            rec += _varint(buttons)
        for k in range(4):
            if mask >> (1 + k) & 1:
                rec += _varint(_zz(stick[k]))
        out += rec
        last, lf, lr = (buttons, tuple(stick)), frame, read
    return bytes(out)


def buttons_text(b: int) -> str:
    names = [n for i, n in enumerate(BUTTONS) if b >> i & 1]
    rest = b & ~((1 << len(BUTTONS)) - 1)
    if rest:
        names.append(hex(rest))
    return "+".join(names) or "-"


def parse_buttons(s: str) -> int:
    if s == "-":
        return 0
    if s.lower().startswith("0x"):
        return int(s, 16)
    b = 0
    for name in s.upper().split("+"):
        if name not in BUTTONS:
            raise SystemExit(f"unknown button {name!r} (one of {' '.join(BUTTONS)})")
        b |= 1 << BUTTONS.index(name)
    return b


def parse_text(text: str) -> list[tuple[int, int, int, tuple[int, int, int, int]]]:
    """the text format to states (read counts: the frames', as the reads clock is only the game's)"""
    states = []
    for n, line in enumerate(text.splitlines(), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        f = line.split()
        t = f[0]
        frame = int(t[1:]) if t.startswith("f") else round(float(t) * RATE)
        buttons = parse_buttons(f[1]) if len(f) > 1 else 0
        stick = tuple(int(v) for v in (f[2:6] + ["0"] * 4)[:4])
        if any(abs(v) > 32767 for v in stick):
            raise SystemExit(f"line {n}: a stick past +-32767")
        if states and frame < states[-1][0]:
            raise SystemExit(f"line {n}: frame {frame} is before the line before's ({states[-1][0]})")
        if states and frame == states[-1][0]:
            states.pop()
        states.append((frame, frame, buttons, stick))
    return states


def to_text(recs, head=None) -> str:
    lines = []
    if head:
        lines.append(f"# HOSIREC1 v{head['version']}, {head['rate']} frames a second, origin present {head['origin_present']}")
    lines.append("# frame buttons lx ly rx ry   # read")
    for frame, read, b, s in recs:
        lines.append(f"f{frame} {buttons_text(b)} {s[0]} {s[1]} {s[2]} {s[3]}   # read {read} ({frame / RATE:.2f} s)")
    return "\n".join(lines) + "\n"


def synth_text(seconds: float, menu_seconds: float, title_wait: float, lr_at: list[float]) -> str:
    """Boot, wait for the title, A through the title, file select and world map into the nearest level (A every 1.5 s;
    a menu that takes no A just waits), then running right (left stick right, Y held: run) with a jump (B) every second
    and a long jump every fifth, a short left run now and then so a wall is not pushed against for the whole time."""
    out = ["# synthetic run (scripts/ps5_replay.py synth)", "0 -"]
    for at in lr_at:   # (the controller screen at boot: "press L and R", from about 5 s)
        out.append(f"{at:.2f} L+R   # the controller screen")
        out.append(f"{at + 0.3:.2f} -")
    t = title_wait
    while t < title_wait + menu_seconds:
        out.append(f"{t:.2f} A   # menus: A")
        out.append(f"{t + 0.15:.2f} -")
        t += 1.5
    out.append(f"{t:.2f} -   # in the level: run and jump")
    play_end = t + seconds
    i = 0
    t += 1.0
    while t < play_end:
        left = i % 12 == 11
        x = -32767 if left else 32767
        hold = 0.6 if i % 5 == 4 else 0.25
        out.append(f"{t:.2f} Y {x} 0 0 0")
        out.append(f"{t + 0.3:.2f} Y+B {x} 0 0 0")
        out.append(f"{t + 0.3 + hold:.2f} Y {x} 0 0 0")
        t += 1.0
        i += 1
    out.append(f"{play_end:.2f} -   # end")
    out.append(f"{play_end + 1:.2f} -")
    return "\n".join(out) + "\n"


# ---- the console (PS5Upload's engine) ----
def _curl() -> str | None:
    for c in ("/mnt/c/Windows/System32/curl.exe", shutil.which("curl.exe") or ""):
        if c and os.path.exists(c):
            return c
    return None


def engine(method: str, path: str, body: dict | None = None, query: dict | None = None, raw: bool = False):
    url = ENGINE + path + ("?" + urllib.parse.urlencode(query) if query else "")
    data = json.dumps(body).encode() if body is not None else None
    curl = _curl() if not os.environ.get("PS5UPLOAD_URL") else None
    if curl:   # (WSL: the engine answers Windows' loopback only)
        cmd = [curl, "-s", "-m", "120", "-X", method, "-w", "\n%{http_code}", url]
        if data is not None:
            cmd += ["-H", "Content-Type: application/json", "--data-binary", "@-"]
        p = subprocess.run(cmd, input=data, capture_output=True, timeout=150)
        if p.returncode:
            raise SystemExit(f"curl.exe failed ({p.returncode}): {p.stderr.decode(errors='replace')}")
        payload, _, code = p.stdout.rpartition(b"\n")
        status = int(code or 0)
    else:
        req = urllib.request.Request(url, data=data, method=method, headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=150) as r:
                payload, status = r.read(), r.status
        except urllib.error.HTTPError as e:
            payload, status = e.read(), e.code
    if status >= 400:
        raise SystemExit(f"{method} {path}: HTTP {status}: {payload[:400].decode(errors='replace')}")
    return payload if raw else json.loads(payload or b"null")


def ps5_get(path: str) -> bytes:
    return engine("GET", "/api/ps5/fs/get", query={"addr": CONSOLE, "path": path}, raw=True)


def ps5_put(path: str, data: bytes) -> None:
    if len(data) > 256 * 1024:
        raise SystemExit(f"{len(data)} bytes: over the engine's 256 KiB small-file write; upload it with upload_file instead")
    engine("POST", "/api/ps5/fs/write-bytes",
           {"addr": CONSOLE, "path": path, "bytes_b64": base64.b64encode(data).decode()})


def ps5_mkdir(path: str) -> None:
    try:
        engine("POST", "/api/ps5/fs/mkdir", {"addr": CONSOLE, "path": path})
    except SystemExit as e:   # (already there)
        if "exist" not in str(e).lower():
            raise


def set_env(lines: dict[str, str]) -> None:
    """longshot_env.txt with this script's lines replaced by `lines` (none: taken out); every other line kept as it was"""
    old = ps5_get(ENV_FILE).decode()
    keep, ours = [], False
    for l in old.splitlines():   # (this script's block: the marker and the lines under it, to a blank or a comment)
        if l.strip() == ENV_MARK:
            ours = True
            continue
        if ours and (not l.strip() or l.lstrip().startswith("#")):
            ours = False
        if not ours and l.split("=", 1)[0].strip() not in ENV_KEYS:
            keep.append(l)
    while keep and not keep[-1].strip():
        keep.pop()
    if lines:
        keep += [ENV_MARK] + [f"{k}={v}" for k, v in lines.items()]
    new = "\n".join(keep) + "\n"
    if new == old:
        print("longshot_env.txt: no change")
        return
    ps5_put(ENV_FILE, new.encode())
    gone = [l for l in old.splitlines() if l not in new.splitlines()]
    added = [l for l in new.splitlines() if l not in old.splitlines()]
    for l in gone:
        print(f"  - {l}")
    for l in added:
        print(f"  + {l}")
    print("longshot_env.txt written; restart the game for it to take effect")


def rec_name(name: str | None, default: str = "input.rec") -> str:
    name = name or default
    if "/" in name:
        return name
    return name if name.endswith(".rec") else name + ".rec"


def runtime_path(name: str) -> str:
    return name if name.startswith("/") else f"{APP0}/{REPLAY_DIR}/{name}"


def console_path(name: str) -> str:
    if name.startswith(APP0 + "/"):
        return APP_DIR + name[len(APP0):]
    return name if name.startswith("/") else f"{APP_DIR}/{REPLAY_DIR}/{name}"


# ---- the frame trace ----
def frames_summary(text: str, label: str, skip: int) -> dict:
    rows = text.splitlines()
    if not rows:
        return {}
    head = rows[0].split(",")
    ms_i = head.index("ms")
    ms = []
    for r in rows[1 + skip:]:
        f = r.split(",")
        if len(f) > ms_i:
            try:
                ms.append(float(f[ms_i]))
            except ValueError:
                pass
    if not ms:
        return {}
    s = sorted(ms)
    q = lambda p: s[min(len(s) - 1, int(p * len(s)))]
    out = {"label": label, "frames": len(ms), "seconds": sum(ms) / 1000, "mean_ms": statistics.fmean(ms), "p50": q(0.5),
           "p95": q(0.95), "p99": q(0.99), "max": s[-1], "over_20ms": sum(m > 20 for m in ms),
           "over_33ms": sum(m > 33.4 for m in ms)}
    return out


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info"); p.add_argument("file")
    p = sub.add_parser("decode"); p.add_argument("file"); p.add_argument("-o")
    p = sub.add_parser("encode"); p.add_argument("file"); p.add_argument("-o", required=True)
    p = sub.add_parser("synth"); p.add_argument("-o", required=True); p.add_argument("--txt")
    p.add_argument("--seconds", type=float, default=60); p.add_argument("--menu-seconds", type=float, default=45)
    p.add_argument("--title-wait", type=float, default=20)
    p.add_argument("--lr-at", default="6,9,12,15", help="seconds to press L+R at (the boot controller screen), comma separated")
    p = sub.add_parser("diff"); p.add_argument("a"); p.add_argument("b")
    p.add_argument("--by", choices=["frame", "read"], default="frame")
    p = sub.add_parser("push"); p.add_argument("file"); p.add_argument("--name")
    p = sub.add_parser("pull"); p.add_argument("name", nargs="?"); p.add_argument("-o")
    p = sub.add_parser("record"); p.add_argument("name", nargs="?")
    p = sub.add_parser("replay"); p.add_argument("name"); p.add_argument("--clock", choices=["presents", "reads"])
    p.add_argument("--no-takeover", action="store_true"); p.add_argument("--record", metavar="NAME")
    p.add_argument("--extra", action="append", default=[], metavar="KEY=VALUE",
                   help="more env lines for this run (HOS_FS_TRACE=1, ...): 'off' takes them out too")
    sub.add_parser("off")
    p = sub.add_parser("restore-save"); p.add_argument("--from", dest="src", default=SAVE_BACKUP)
    p.add_argument("--user", default="5a3c9e1f0b7d24680000000000000001", help="the save folder's user id")
    p.add_argument("--check", action="store_true")
    sub.add_parser("env")
    p = sub.add_parser("log"); p.add_argument("--grep", default="hid: re"); p.add_argument("-o")
    p = sub.add_parser("frames"); p.add_argument("csv", nargs="*"); p.add_argument("--pull", action="store_true")
    p.add_argument("--save", default="longshot_frames.csv"); p.add_argument("--skip", type=int, default=0,
                                                                          help="leave out the first N frames (boot)")
    a = ap.parse_args()

    if a.cmd == "info":
        head, recs = read_rec(Path(a.file).read_bytes())
        end = recs[-1] if recs else (0, 0, 0, ())
        changes = sum(1 for i in range(1, len(recs)) if recs[i][2:] != recs[i - 1][2:])
        print(f"{a.file}: {Path(a.file).stat().st_size} bytes, {len(recs)} records ({changes} changes), "
              f"{end[0]} frames ({end[0] / RATE:.1f} s), {end[1]} reads; origin present {head['origin_present']}")
    elif a.cmd == "decode":
        head, recs = read_rec(Path(a.file).read_bytes())
        t = to_text(recs, head)
        Path(a.o).write_text(t) if a.o else sys.stdout.write(t)
    elif a.cmd == "encode":
        data = write_rec(parse_text(Path(a.file).read_text()))
        Path(a.o).write_bytes(data)
        print(f"{a.o}: {len(data)} bytes")
    elif a.cmd == "synth":
        t = synth_text(a.seconds, a.menu_seconds, a.title_wait, [float(x) for x in a.lr_at.split(",") if x.strip()])
        if a.txt:
            Path(a.txt).write_text(t)
        states = parse_text(t)
        Path(a.o).write_bytes(write_rec(states))
        print(f"{a.o}: {Path(a.o).stat().st_size} bytes, {states[-1][0]} frames ({states[-1][0] / RATE:.1f} s)")
    elif a.cmd == "diff":
        _, ra = read_rec(Path(a.a).read_bytes())
        _, rb = read_rec(Path(a.b).read_bytes())
        k = 0 if a.by == "frame" else 1

        def at(recs, t):   # (the state in force at t: the last record at or before it)
            lo, hi, best = 0, len(recs) - 1, None
            while lo <= hi:
                m = (lo + hi) // 2
                if recs[m][k] <= t:
                    best, lo = recs[m], m + 1
                else:
                    hi = m - 1
            return best[2:] if best else (0, (0, 0, 0, 0))

        times = sorted({r[k] for r in ra} | {r[k] for r in rb})
        end = min(ra[-1][k], rb[-1][k])
        for t in times:
            if t >= end:   # (the last: a replay lets go of everything as it ends)
                break
            if at(ra, t) != at(rb, t):
                print(f"first difference at {a.by} {t} ({t / RATE:.2f} s): {a.a} {at(ra, t)} vs {a.b} {at(rb, t)}")
                sys.exit(1)
        print(f"same input up to {a.by} {end}" + (f" ({end / RATE:.1f} s)" if not k else "") +
              f"; lengths {ra[-1][k]} and {rb[-1][k]}")
    elif a.cmd == "push":
        data = Path(a.file).read_bytes()
        read_rec(data)
        name = rec_name(a.name or Path(a.file).name)
        ps5_mkdir(f"{APP_DIR}/{REPLAY_DIR}")
        ps5_put(console_path(name), data)
        print(f"{console_path(name)}: {len(data)} bytes (the game opens {runtime_path(name)})")
    elif a.cmd == "pull":
        name = rec_name(a.name)
        data = ps5_get(console_path(name))
        out = a.o or Path(name).name
        Path(out).write_bytes(data)
        head, recs = read_rec(data)
        print(f"{out}: {len(data)} bytes, {len(recs)} records, {recs[-1][0] if recs else 0} frames")
    elif a.cmd == "record":
        ps5_mkdir(f"{APP_DIR}/{REPLAY_DIR}")
        set_env({"HOS_INPUT_RECORD": runtime_path(rec_name(a.name))})
    elif a.cmd == "replay":
        lines = {"HOS_INPUT_REPLAY": runtime_path(rec_name(a.name))}
        if a.clock == "reads":
            lines["HOS_INPUT_REPLAY_CLOCK"] = "reads"
        if a.no_takeover:
            lines["HOS_INPUT_REPLAY_TAKEOVER"] = "0"
        if a.record:
            lines["HOS_INPUT_RECORD"] = runtime_path(rec_name(a.record))
        for kv in a.extra:
            k, _, v = kv.partition("=")
            lines[k.strip()] = v.strip()
        set_env(lines)
    elif a.cmd == "off":
        set_env({})
    elif a.cmd == "restore-save":   # (a replay matches its recording only from the same save: the course, the map)
        differ = 0
        for f in SAVE_FILES:
            src, dst = f"{a.src}/{a.user}/{f}", f"{SAVE_DIR}/{a.user}/{f}"
            want = ps5_get(src)
            if ps5_get(dst) == want:
                print(f"{f}: already as in {a.src}")
                continue
            differ += 1
            if a.check:
                print(f"{f}: differs")
                continue
            ps5_put(dst, want)   # (fs/copy is refused over the game's own files; a write of the bytes is not)
            ok = ps5_get(dst) == want
            print(f"{f}: {'restored' if ok else 'WRITE DID NOT TAKE'}")
            if not ok:
                sys.exit(1)
        if a.check and differ:
            sys.exit(2)
    elif a.cmd == "env":
        sys.stdout.write(ps5_get(ENV_FILE).decode())
    elif a.cmd == "log":
        text = ps5_get(LOG_FILE).decode(errors="replace")
        if a.o:
            Path(a.o).write_text(text)
        for line in text.splitlines():
            if a.grep in line:
                print(line)
    elif a.cmd == "frames":
        files = list(a.csv)
        if a.pull:
            Path(a.save).write_bytes(ps5_get(FRAMES_FILE))
            files.append(a.save)
        if not files:
            raise SystemExit("frames: give CSV files, or --pull")
        cols = ["frames", "seconds", "mean_ms", "p50", "p95", "p99", "max", "over_20ms", "over_33ms"]
        print(f"{'file':40} " + " ".join(f"{c:>9}" for c in cols))
        for f in files:
            s = frames_summary(Path(f).read_text(), f, a.skip)
            if s:
                print(f"{f[-40:]:40} " + " ".join(f"{s[c]:9.2f}" if isinstance(s[c], float) else f"{s[c]:9}" for c in cols))


if __name__ == "__main__":
    main()
