"""The Insert (F1) overlay's translations, checked and counted. Standard library only: no game, no compiler.

    python -I scripts/menu_i18n.py              # the problems found; exit 1 when there is one
    python -I scripts/menu_i18n.py --report F   # the per-language coverage, written to F

What must hold (tests/test_menu_i18n_coverage.py, CI):
  - the catalog (gpu/vk/menu_i18n.h) and every overlay source is valid UTF-8;
  - every language of kLangs has every key, none empty, with the key's printf conversions in order and its outer spaces;
  - a translation that is the English itself is on scripts/menu_i18n_allow.txt;
  - every string literal of the overlay's sources is a catalog key, plainly not shown (a log line, an id, a variable's
    name), or on the allowlist under the reason it stays English.
The English fallback at runtime (vk_menu_i18n.cpp) is a safety net: nothing here counts it as a translation.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
ALLOW = Path(__file__).resolve().with_name("menu_i18n_allow.txt")
CATALOG = ROOT / "gpu" / "vk" / "menu_i18n.h"


def overlay_files(root=ROOT):
    vk = root / "gpu" / "vk"
    out = [vk / n for n in ("vk_menu.cpp", "vk_ui.h", "menu_module.h", "fps_stats.h", "upscaler_rows.h", "upscale_route.h")]
    out += sorted((vk / "menu").glob("*.cpp"))
    out += [root / "host" / "wonder_online" / "menu.inc"]
    return out


# (host files whose texts reach the overlay: only these functions' and statements' literals are the overlay's)
HOST_PARTS = {
    "host/mods.c": (r"static void list_note\(", r"static void mod_text\("),
    "host/cheats.c": (r"static const char \*vm_unsupported\(", r"static int classify\("),
    "host/wonder_online/transport.cpp": (r"\bstatus\(", r"\bstatusText = ", r"static const char \*const formats",
                                         r"\btext = \"Online profile"),
}
# (a literal inside a call of one of these is not drawn)
NOT_SHOWN_CALLS = {
    "logf", "hos_log", "logOnline", "printf", "fprintf", "getenv", "env_on", "env_int", "strcmp", "strncmp", "strstr",
    "_stricmp", "fopen", "diag", "static_assert", "assert", "GetProcAddress", "GetModuleHandleW", "GetModuleHandleA",
    "LoadLibraryA", "sscanf", "before", "after", "find", "menu_on_tab", "place",
}
TOKEN = re.compile(r"""//[^\n]*|/\*.*?\*/|"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'|[A-Za-z_]\w*|\s+|.""", re.S)


def literals(text):
    """[(line, literal as written without quotes)] of the literals that can be drawn: adjacent ones joined, comments,
    preprocessor lines, .key = ids and the NOT_SHOWN_CALLS' arguments left out"""
    text = re.sub(r"^[ \t]*#(?:[^\n]*\\\n)*[^\n]*", lambda m: "\n" * m.group().count("\n"), text, flags=re.M)
    out, stack, last_word, parts, line, start = [], [], "", [], 1, 0
    recent = []

    def flush():
        if parts and not any(c in NOT_SHOWN_CALLS for c in stack) and recent[-2:] != [".key", "="]:
            out.append((start, "".join(parts)))
        parts.clear()

    for m in TOKEN.finditer(text):
        t = m.group()
        if t[0] == '"':
            if not parts:
                start = line
            parts.append(t[1:-1])
        elif t.isspace() or t.startswith("//") or t.startswith("/*"):
            pass
        else:
            flush()
            if t == "(":
                stack.append(last_word)
            elif t == ")" and stack:
                stack.pop()
            if t[0].isalpha() or t[0] == "_":
                last_word = (recent and recent[-1] == "." and "." or "") + t
                recent.append(last_word)
                last_word = t
            else:
                last_word = ""
                recent.append(t)
            del recent[:-3]
        line += t.count("\n")
    flush()
    return out


def part_of(text, pattern):
    """The pieces of text a HOST_PARTS pattern names: a function's body, or a statement up to its ';'"""
    out = []
    for m in re.finditer(pattern, text):
        depth, i, function = 0, m.start(), pattern.startswith("static ") and "formats" not in pattern
        while i < len(text):
            t = TOKEN.match(text, i).group()
            if t in "({[" and len(t) == 1:
                depth += 1
            elif t in ")}]" and len(t) == 1:
                depth -= 1
                if function and t == "}" and depth == 0:
                    break
                if depth < 0:
                    break
            elif t == ";" and depth == 0 and not function:
                break
            i += len(t)
        out.append((text.count("\n", 0, m.start()), text[m.start():i + 1]))
    return out


def not_a_text(s):
    """Plainly no words: no two letters outside its conversions and escapes, or one word of an id, a path or a file"""
    bare = re.sub(r"%[-+#0]*\d*(?:\.\d+)?[lhz]*[sducxXgf%]|\\.", " ", s)
    if not re.search(r"[A-Za-z]{2}", bare):
        return True
    return bool(re.fullmatch(r"[a-z0-9_.:@=\-/\\%*?\[\]{}]+|[A-Z0-9_]+(=\d)?|%?[a-z0-9_]*=%[a-z0-9,%]+(\\n)?|[a-z]+[A-Z]\w*", s))


def source_texts(root=ROOT):
    """[(file, line, literal)] of everything the overlay can draw"""
    out = []
    for path in overlay_files(root):
        rel = path.relative_to(root).as_posix()
        out += [(rel, n, s) for n, s in literals(path.read_text(encoding="utf-8"))]
    for rel, patterns in HOST_PARTS.items():
        text = (root / rel).read_text(encoding="utf-8")
        for pattern in patterns:
            for at, piece in part_of(text, pattern):
                out += [(rel, at + n, s) for n, s in literals(piece)]
    return [(f, n, s) for f, n, s in out if not not_a_text(s)]


def catalog(path=CATALOG):
    """({table: [(key, text)]}, [(code, name, table)], [problems]) as menu_i18n.h writes them"""
    src = path.read_bytes().decode("utf-8")
    tables, problems = {}, []
    for name, body in re.findall(r"inline constexpr Entry (k\w+)\[\] = \{\r?\n(.*?)\r?\n\};", src, re.S):
        tables[name] = []
        for line in body.splitlines():
            m = re.fullmatch(r'    \{"((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\},', line)
            if m:
                tables[name].append(m.groups())
            elif line.strip() and not line.strip().startswith("//"):
                problems.append("%s: a line the checks cannot read: %s" % (name, line.strip()[:80]))
    langs = re.findall(r'^    (?:\{|lang\()"([\w-]+)", "((?:[^"\\]|\\.)*)", (\w+)', src, re.M)
    return tables, langs, problems


def allowlist(path=ALLOW):
    """{section: set of texts}: [term], [same <code>], [hidden], [english], [internal]"""
    out, section = {}, None
    for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("["):
            section = line.strip("[]")
            out.setdefault(section, set())
            continue
        if not (section and len(line) >= 2 and line[0] == '"' == line[-1]):
            raise ValueError("%s:%d: not a quoted text under a [section]" % (path.name, n))
        out[section].add(line[1:-1])
    return out


def conversions(s):
    return re.findall(r"%[-+#0]*\d*(?:\.\d+)?[lhz]*[sducxXgf%]", s)


def check(root=ROOT):
    problems = []
    for path in overlay_files(root) + [root / rel for rel in HOST_PARTS] + [root / "gpu" / "vk" / "menu_i18n.h"]:
        try:
            path.read_bytes().decode("utf-8")
        except UnicodeDecodeError as e:
            problems.append("%s: not UTF-8 at byte %d" % (path.relative_to(root).as_posix(), e.start))
    if problems:
        return problems
    tables, langs, problems = catalog(root / "gpu" / "vk" / "menu_i18n.h")
    allow = allowlist()
    keys = set().union(*(dict(t) for t in tables.values()))
    codes = {table: code for code, _, table in langs if table != "nullptr"}
    if set(codes) != set(tables):
        problems.append("kLangs and the tables do not match: %s" % sorted(set(codes) ^ set(tables)))
    term = allow.get("term", set())
    for table, pairs in tables.items():
        code = codes.get(table, table)
        have = dict(pairs)
        if len(have) != len(pairs):
            problems.append("%s: a key twice" % code)
        for key in sorted(keys - set(have)):
            problems.append('%s: missing "%s"' % (code, key))
        for key, text in pairs:
            if "�" in text or any(ord(c) < 32 for c in text):
                problems.append('%s: a broken character in "%s"' % (code, key))
            if not text.strip():
                problems.append('%s: empty "%s"' % (code, key))
                continue
            if conversions(key) != conversions(text):
                problems.append('%s: placeholders of "%s": %s, not %s' % (code, key, conversions(text), conversions(key)))
            if key.count("\\n") != text.count("\\n"):
                problems.append('%s: line breaks of "%s"' % (code, key))
            if key[: len(key) - len(key.lstrip(" "))] != text[: len(text) - len(text.lstrip(" "))] or \
               key[len(key.rstrip(" ")):] != text[len(text.rstrip(" ")):]:
                problems.append('%s: the outer spaces of "%s"' % (code, key))
            if text == key and not not_a_text(key) and key not in term and key not in allow.get("same " + code, set()):
                problems.append('%s: "%s" is left in English (translate it, or allow it)' % (code, key))
    excused = term | allow.get("hidden", set()) | allow.get("english", set()) | allow.get("internal", set())
    used = set()
    for rel, line, s in source_texts(root):
        if s in keys or s.rstrip(" ") in keys:
            continue
        if s in excused:
            used.add(s)
            continue
        problems.append('%s:%d: "%s" is not in the catalog (gpu/vk/menu_i18n.h) or the allowlist' % (rel, line, s))
    for section in ("hidden", "english", "internal"):
        for s in sorted(allow.get(section, set()) - used):
            problems.append('allowlist [%s]: "%s" is no longer needed' % (section, s))
    return problems


def report(root=ROOT):
    tables, langs, _ = catalog(root / "gpu" / "vk" / "menu_i18n.h")
    allow = allowlist()
    keys = set().union(*(dict(t) for t in tables.values()))
    lines = ["# In-game menu translations", "",
             "Written by `python -I scripts/menu_i18n.py --report docs/menu-translations.md`. %d texts a language." % len(keys), "",
             "| Language | Code | Translated | Same as English on purpose | Missing | Native-speaker review |",
             "|---|---|---|---|---|---|"]
    for code, name, table in langs:
        if table == "nullptr":
            continue
        have = dict(tables[table])
        same = sum(1 for k, v in have.items() if k == v)
        lines.append("| %s | %s | %d | %d | %d | needed |" % (name, code, len(have) - same, same, len(keys - set(have))))
    lines += ["", "Coverage says a text exists, not that it reads well. Every table is machine-made and none has been checked "
              "by a native speaker: corrections are one line each in `gpu/vk/menu_i18n.h`.", "",
              "Intentionally the same in every language (product names, button and key labels, units): see "
              "`[term]` in `scripts/menu_i18n_allow.txt`."]
    return "\n".join(lines) + "\n"


def main(argv):
    if len(argv) == 3 and argv[1] == "--report":
        Path(argv[2]).write_bytes(report().encode("utf-8"))
        return 0
    problems = check()
    for p in problems:
        print(p)
    print("%d problem(s)" % len(problems))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main(sys.argv))
