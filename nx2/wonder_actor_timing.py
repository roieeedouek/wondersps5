"""Apply the confirmed Shadow Mario clock fix only to the Switch 2 Wonder build."""
from pathlib import Path
import whole_write
import wonder_shadow_ticks

BUILD_ID = "ec47e6f8846d2a7b6892e2682845c7255f7117ae"
ADDRESSES = set(wonder_shadow_ticks.ADDRESSES)

PATCHES = (
    ("815ddea0", wonder_shadow_ticks.patch, "WONDER_SHADOW_TICK_CARRY"),
)


def apply(gen):
    counts = [0] * len(PATCHES)
    for path in Path(gen).glob("code_*.c"):
        with path.open(encoding="utf-8", newline="") as f:
            text = f.read()
        out = text
        for n, (address, patch, marker) in enumerate(PATCHES):
            if "void f_" + address + "(" in text:
                out = patch(out)
                counts[n] += out.count(marker)
        if out != text:
            whole_write.write_whole(str(path), out, newline="")
    if counts != [1]:
        raise RuntimeError(f"Wonder fractional actor timer patches incomplete: {counts}")
    print("Wonder fractional actor timing: Shadow Mario", flush=True)
