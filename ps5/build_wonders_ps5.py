#!/usr/bin/env python3
"""WondersPS5 — Build, cross-compile, link, sign, and package Super Mario Bros. Wonder (Switch 2 Edition) for PS5."""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KIT_ROOT = Path(os.environ.get("PS5_KIT_ROOT", str(Path.home() / "ps5-kit"))).resolve()
KIT_DIR = KIT_ROOT / "kit"
TOOLS_BIN = KIT_ROOT / "tools" / "bin"
CLANG = TOOLS_BIN / "clang"
LLD = TOOLS_BIN / "ld.lld"
LLVM_NM = TOOLS_BIN / "llvm-nm"
PS5_NATIVE_TOOL = TOOLS_BIN / "ps5-native-tool"

HEADERS_ROOT = ROOT / "build" / "ps5-headers"
VK_INC = HEADERS_ROOT / "cpm" / "vulkanheaders" / "v1.4.345" / "include"
SPIRV_INC = HEADERS_ROOT / "cpm" / "spirv-headers" / "vulkan-sdk-1.4.341.0" / "include"
VMA_INC = HEADERS_ROOT / "cpm" / "vulkanmemoryallocator" / "v3.3.0" / "include"
FFMPEG_INC = HEADERS_ROOT / "ffmpeg" / "include"

TITLE_ID = "PPSA99201"
CONCEPT_ID = "99201"
CONTENT_ID = "UP9000-PPSA99201_00-WONDERSPS5RECOMP"
TITLE_NAME = "Super Mario Bros. Wonder PS5"
VERSION_STR = "wonders-ps5-0.1.0"
PS5_NUP_PATH = "/data/wonders-ps5/game.nup"

HOST_SKIP = frozenset({
    "display.c",
    "mf_av1.c",
    "dav1d_av1.c",
    "rx_nowgpu.c",
    "pgo_rt.c",
    "hos_tracy_game.c",
    "hos_sdl.c",           # replaced by host/ps5/hos_sdl_ps5.c
    "mingw_msvc_shims.c",
    "msvc_oldnames.c",
    "pad_switch2.c",       # desktop USB/BT Switch 2 controller
    "rumble_renhdrum.c",   # desktop RenHDrum DLL (stubbed in host/ps5/longshot_ps5.c)
})

VK_SKIP = frozenset({
    "vk_ngx_msvc_rt.cpp",
})

MODELS = {
    "base": {
        "name": "PS5 / PS5 Slim",
        "attribute3": 0x140040,
        "env": {
            "HOS_PS5_DISPLAY": "3840x2160",
            "HOS_OUTPUT_RES": "3840x2160",
            "HOS_PS5_HZ": "120",
            "HOS_FPS_MAX": "120",
            "HOS_PS5_ZERO_FIRST": "1",
            "HOS_PS5_CPU": "0",
            "RX_VK_PRECOMPILE": "1",
            "RX_VK_PROGRAM_CACHE_ZSTD": "1",
            "RX_VK_COMPILE_SHADERS": "most",
            "RX_VK_TRANSLATE_WAIT_MS": "2",
            "RX_VK_PIPE_WAIT_MS": "0",
            "RX_VK_WORKERS": "8",
            "RX_VK_LOAD_WORKERS": "4",
            "RX_VK_LOAD_WORKERS_LOADING": "6",
            "RX_VK_TEX_AHEAD_MS": "8",
            "RX_VK_TEX_MAX_DIM": "4096",
            "RX_VK_TEX_SKIP_MB": "128",
            "RX_VK_ASTC_BC_ALL": "1",
            "RX_VK_ASTC_BC_MB": "0",
            "RX_VK_PACE": "1",
            "RX_VK_FSR_FG": "0",
            "RX_VK_DESC_POOL_DIV": "4",
            "RX_VK_IMPORT_CHUNK_MB": "4",
            "RX_VK_IMPORT_SPAN_MB": "16",
            "MESA_SHADER_CACHE_DIR": "/app0/cache/mesa-cache",
            "MESA_SHADER_CACHE_MAX_SIZE": "2G",
        },
    },
    "pro": {
        "name": "PS5 Pro",
        "attribute3": 0x8540040,
        "env": {
            "HOS_PS5_DISPLAY": "3840x2160",
            "HOS_OUTPUT_RES": "3840x2160",
            "HOS_PS5_HZ": "120",
            "HOS_FPS_MAX": "120",
            "HOS_PS5_ZERO_FIRST": "1",
            "HOS_PS5_CPU": "0",
            "RX_VK_PRECOMPILE": "1",
            "RX_VK_PROGRAM_CACHE_ZSTD": "1",
            "RX_VK_COMPILE_SHADERS": "most",
            "RX_VK_TRANSLATE_WAIT_MS": "2",
            "RX_VK_PIPE_WAIT_MS": "0",
            "RX_VK_WORKERS": "8",
            "RX_VK_LOAD_WORKERS": "4",
            "RX_VK_LOAD_WORKERS_LOADING": "6",
            "RX_VK_TEX_AHEAD_MS": "8",
            "RX_VK_TEX_MAX_DIM": "4096",
            "RX_VK_TEX_SKIP_MB": "128",
            "RX_VK_ASTC_BC_ALL": "1",
            "RX_VK_ASTC_BC_MB": "0",
            "RX_VK_PACE": "1",
            "RX_VK_FSR_FG": "0",
            "RX_VK_DESC_POOL_DIV": "4",
            "RX_VK_IMPORT_CHUNK_MB": "4",
            "RX_VK_IMPORT_SPAN_MB": "16",
            "MESA_SHADER_CACHE_DIR": "/app0/cache/mesa-cache",
            "MESA_SHADER_CACHE_MAX_SIZE": "4G",
        },
    },
}


def load_kit() -> dict:
    p = KIT_DIR / "kit.json"
    if not p.is_file():
        raise SystemExit(f"Missing ps5-kit kit.json at {p}")
    return json.loads(p.read_text(encoding="utf-8"))


def expand_kit(items: list[str], extra: dict[str, str] | None = None) -> list[str]:
    vals = {"kit": str(KIT_DIR)}
    if extra:
        vals.update(extra)
    out = []
    for item in items:
        s = item
        for k, v in vals.items():
            s = s.replace("{" + k + "}", v)
        out.append(s)
    return out


def shader_stamp_hex() -> str:
    sys.path.insert(0, str(ROOT / "nx2"))
    import translator_files  # type: ignore
    return translator_files.stamp(str(ROOT / "gpu" / "vk"))


def ensure_rt64(rt64_dir: Path, gen_dir: Path | None = None) -> Path:
    rt64_dir.mkdir(parents=True, exist_ok=True)
    if not ((rt64_dir / "a64.h").is_file() and (rt64_dir / "a64_rt.c").is_file()):
        sys.path.insert(0, str(ROOT / "nx2"))
        import rtgen  # type: ignore
        rtgen.write(str(rt64_dir))
    has_real_gen = gen_dir is not None and (gen_dir / "a64_fpx.h").is_file() and (gen_dir / "a64_suyu.h").is_file()
    if has_real_gen:
        # Remove temporary placeholders so #include "a64_fpx.h"/"a64_suyu.h" from rt64/a64.h resolves to gen_dir!
        (rt64_dir / "a64_fpx.h").unlink(missing_ok=True)
        (rt64_dir / "a64_suyu.h").unlink(missing_ok=True)
        return rt64_dir
    if not (rt64_dir / "a64_suyu.h").is_file():
        sys.path.insert(0, str(ROOT / "nx2"))
        sys.path.insert(0, str(ROOT / "third_party" / "a64-kit" / "lift"))
        import a64_rtgen  # type: ignore
        import suyu_rt_fixes  # type: ignore
        suyu_rt_fixes.install()
        (rt64_dir / "a64_suyu.h").write_text(a64_rtgen.runtime_h(), encoding="utf-8", newline="\n")
    if not (rt64_dir / "a64_fpx.h").is_file():
        (rt64_dir / "a64_fpx.h").write_text(
            "/* placeholder until gen/a64_fpx.h is generated by lift */\n"
            "#pragma once\n"
            "#include <stdint.h>\n"
            "#include <string.h>\n"
            "static inline void a64_vset64(void *v, uint64_t x) { memcpy(v, &x, 8); memset((uint8_t *)v + 8, 0, 8); }\n",
            encoding="utf-8",
        )
    return rt64_dir


def ensure_ui_fonts(gen_vk_dir: Path) -> Path:
    out_cpp = gen_vk_dir / "ui_fonts.cpp"
    if out_cpp.is_file():
        return out_cpp
    gen_vk_dir.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [sys.executable, str(ROOT / "nx2" / "ui_fonts.py"), str(out_cpp)],
        cwd=str(ROOT),
        check=True,
    )
    return out_cpp


def host_sources() -> list[Path]:
    host_dir = ROOT / "host"
    srcs = sorted(p for p in host_dir.glob("*.c") if p.name not in HOST_SKIP)
    srcs += [
        host_dir / "posix" / "win32_posix.c",
        host_dir / "posix" / "display_sdl.c",
        host_dir / "posix" / "linux_stubs.c",
    ]
    srcs += sorted((host_dir / "ps5").glob("*.c"))
    return srcs


def vk_sources(gen_vk_dir: Path) -> list[Path]:
    vk_dir = ROOT / "gpu" / "vk"
    srcs: list[Path] = []
    srcs += sorted(vk_dir.glob("*.cpp"))
    srcs += sorted((vk_dir / "menu").glob("*.cpp"))
    srcs += sorted((vk_dir / "eden").rglob("*.cpp"))
    srcs += sorted((vk_dir / "sirit" / "src").rglob("*.cpp"))
    srcs = [p for p in srcs if p.name not in VK_SKIP and "test" not in p.stem.lower() and "/tests/" not in p.as_posix()]
    srcs += [
        ROOT / "gpu" / "third_party" / "suyu" / "video_core" / "textures" / "decoders.cpp",
        ROOT / "gpu" / "third_party" / "suyu" / "video_core" / "textures" / "astc.cpp",
        ROOT / "third_party" / "imgui" / "imgui.cpp",
        ROOT / "third_party" / "imgui" / "imgui_draw.cpp",
        ROOT / "third_party" / "imgui" / "imgui_tables.cpp",
        ROOT / "third_party" / "imgui" / "imgui_widgets.cpp",
        ROOT / "third_party" / "imgui" / "backends" / "imgui_impl_vulkan.cpp",
        ensure_ui_fonts(gen_vk_dir),
    ]
    return srcs


def compile_one(args: tuple[list[str], Path, Path, bool]) -> tuple[Path, int, str]:
    cmd, src, obj, force = args
    obj.parent.mkdir(parents=True, exist_ok=True)
    dep = obj.with_suffix(".d")
    if not force and obj.is_file() and obj.stat().st_mtime >= src.stat().st_mtime:
        return src, 0, ""
    full_cmd = cmd + ["-MMD", "-MF", str(dep), "-c", str(src), "-o", str(obj)]
    p = subprocess.run(full_cmd, capture_output=True, text=True)
    out = (p.stdout + p.stderr).strip()
    return src, p.returncode, out


def run_compile_batch(
    label: str,
    jobs: list[tuple[list[str], Path, Path, bool]],
    max_workers: int,
) -> list[Path]:
    t0 = time.time()
    failed: list[tuple[Path, str]] = []
    objs = [j[2] for j in jobs]
    done = 0
    total = len(jobs)
    with concurrent.futures.ThreadPoolExecutor(max_workers=max_workers) as ex:
        futs = [ex.submit(compile_one, j) for j in jobs]
        for fut in concurrent.futures.as_completed(futs):
            src, rc, out = fut.result()
            done += 1
            if rc != 0:
                failed.append((src, out))
                rel = src.relative_to(ROOT) if src.is_relative_to(ROOT) else src
                print(f"[{label}] FAIL ({done}/{total}) {rel}:\n{out[:2000]}", flush=True)
            elif done % 25 == 0 or done == total:
                print(f"[{label}] {done}/{total} ({time.time() - t0:.1f}s)", flush=True)
    if failed:
        print(f"[{label}] {len(failed)}/{total} files FAILED.", flush=True)
        sys.exit(1)
    print(f"[{label}] ALL {total} files compiled cleanly in {time.time() - t0:.1f}s!", flush=True)
    return objs


def host_common_flags(kit_data: dict, rt64_dir: Path, gen_dir: Path | None) -> list[str]:
    tf = expand_kit(kit_data["target_flags"])
    fl = [
        str(CLANG),
        *tf,
        "-march=znver2",
        "-ffp-contract=off",
        "-mcx16",
        "-O2",
        "-g0",
        "-DNDEBUG",
        "-fno-strict-aliasing",
        "-ffunction-sections",
        "-fdata-sections",
        "-D_GNU_SOURCE",
        "-DA64_HOST_BASE=0x1000000000ULL",
        "-DA64_POLLING",
        "-DA64_WRITE_TRACK",
        "-DA64_MARK_BITMAP",
        "-Dmkdir=hos_ps5_mkdir",
        "-DLONGSHOT_RELEASE",
        f'-DLONGSHOT_VERSION="{VERSION_STR}"',
        "-I" + str(ROOT / "host" / "posix"),
        "-I" + str(ROOT / "host"),
        "-I" + str(rt64_dir),
        "-I" + str(ROOT / "third_party" / "a64-kit" / "rt"),
        "-I" + str(ROOT / "third_party" / "opus" / "include"),
        "-I" + str(ROOT / "third_party" / "zstd" / "lib"),
        "-isystem", str(VK_INC),
        "-isystem", str(FFMPEG_INC),
        "-Wno-deprecated-declarations",
        "-Wno-unreachable-code-generic-assoc",
    ]
    if gen_dir:
        idx = fl.index("-I" + str(rt64_dir))
        fl.insert(idx, "-I" + str(gen_dir))
    return fl


def vk_common_flags(kit_data: dict) -> list[str]:
    tf = expand_kit(kit_data["target_flags"])
    stamp = shader_stamp_hex()
    return [
        str(CLANG),
        "-x", "c++",
        *tf,
        "-std=c++20",
        "-fexceptions",
        "-fcxx-exceptions",
        "-march=znver2",
        "-ffp-contract=off",
        "-mcx16",
        "-O2",
        "-g0",
        "-DNDEBUG",
        "-fno-strict-aliasing",
        "-ffunction-sections",
        "-fdata-sections",
        "-D_GNU_SOURCE",
        "-DA64_HOST_BASE=0x1000000000ULL",
        "-DVK_NO_PROTOTYPES",
        "-DMKWVK_BUILDING",
        "-DMKWVK_INCLUDES=2",
        "-DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS=1",
        "-DIMGUI_DISABLE_WIN32_FUNCTIONS=1",
        "-DIMGUI_IMPL_VULKAN_NO_PROTOTYPES",
        "-Dmkdir=hos_ps5_mkdir",
        "-DLONGSHOT_RELEASE",
        f'-DLONGSHOT_VERSION="{VERSION_STR}"',
        f"-DLONGSHOT_SHADER_STAMP=0x{stamp}ull",
        "-include", str(ROOT / "host" / "ps5" / "win32_ps5.h"),
        "-include", "algorithm",
        "-include", "cstdio",
        "-include", "cstdlib",
        "-include", "cstring",
        "-include", "functional",
        "-include", "string",
        "-include", "vector",
        "-I" + str(ROOT / "host" / "posix"),
        "-I" + str(ROOT / "gpu" / "vk"),
        "-I" + str(ROOT / "gpu" / "vk" / "compat"),
        "-I" + str(ROOT / "gpu" / "vk" / "eden"),
        "-I" + str(ROOT / "gpu" / "vk" / "sirit" / "include"),
        "-I" + str(ROOT / "gpu" / "vk" / "sirit" / "src"),
        "-I" + str(ROOT / "gpu" / "third_party" / "suyu"),
        "-I" + str(ROOT / "gpu" / "compat"),
        "-I" + str(ROOT / "gpu" / "render"),
        "-I" + str(ROOT / "third_party" / "imgui"),
        "-I" + str(ROOT / "third_party" / "imgui" / "backends"),
        "-I" + str(ROOT / "third_party" / "zstd" / "lib"),
        "-isystem", str(VK_INC),
        "-isystem", str(SPIRV_INC),
        "-isystem", str(VMA_INC),
        "-Wno-everything",
    ]


def build_host(kit_data: dict, work_dir: Path, jobs: int, force: bool) -> list[Path]:
    gen_dir = work_dir / "lift" / "sa" / "gen"
    rt64_dir = ensure_rt64(work_dir / "rt64", gen_dir if gen_dir.is_dir() else None)
    base_cmd = host_common_flags(kit_data, rt64_dir, gen_dir if gen_dir.is_dir() else None)
    obj_dir = work_dir / "obj" / "host"
    tasks = []
    for src in host_sources():
        rel = src.relative_to(ROOT / "host").as_posix().replace("/", "_")[:-2]
        obj = obj_dir / f"host_{rel}.o"
        cmd = list(base_cmd)
        if src.name == "win32_ps5.c":
            cmd = [c for c in cmd if c != "-Dmkdir=hos_ps5_mkdir"]
        tasks.append((cmd, src, obj, force))
    tasks.append((base_cmd, rt64_dir / "a64_rt.c", obj_dir / "rt64_a64_rt.o", force))
    return run_compile_batch("host", tasks, jobs)


def build_vk(kit_data: dict, work_dir: Path, jobs: int, force: bool) -> list[Path]:
    gen_vk_dir = work_dir / "gen_vk"
    base_cmd = vk_common_flags(kit_data)
    obj_dir = work_dir / "obj" / "vk"
    tasks = []
    for src in vk_sources(gen_vk_dir):
        rel = src.relative_to(ROOT).as_posix().replace("/", "_")[:-4]
        obj = obj_dir / f"vk_{rel}.o"
        tasks.append((base_cmd, src, obj, force))
    return run_compile_batch("vk", tasks, jobs)


def stage_lift(game_path: Path, work_dir: Path, lift_jobs: int, ps5_nup_path: str) -> Path:
    exefs_dir = work_dir / "game" / "exefs"
    if game_path.is_file() and game_path.suffix.lower() == ".nup":
        stamp = f"{game_path.stat().st_size} {int(game_path.stat().st_mtime)}"
        mark = work_dir / "game" / ".from"
        if not ((exefs_dir / "main").is_file() and mark.is_file() and mark.read_text() == stamp):
            print(f"[lift] Extracting exefs from {game_path} ...", flush=True)
            shutil.rmtree(work_dir / "game", ignore_errors=True)
            (work_dir / "game").mkdir(parents=True, exist_ok=True)
            subprocess.run(
                [sys.executable, "-u", str(ROOT / "nx2" / "nup.py"), str(game_path),
                 "--extract", str(work_dir / "game"), "--title", "wonder", "--only", "exefs"],
                cwd=str(ROOT),
                check=True,
            )
            if not (exefs_dir / "main").is_file():
                raise SystemExit("Extraction produced no exefs/main")
            mark.write_text(stamp)
        else:
            print("[lift] exefs already extracted.", flush=True)

        # Write PS5 RomFS + DLC indexes pointing directly to ps5_nup_path on the console!
        idx_dir = work_dir / "indexes"
        idx_dir.mkdir(parents=True, exist_ok=True)
        romfs_idx = idx_dir / "wondershot_romfs.idx"
        dlc_idx = idx_dir / "wondershot_dlc.idx"
        if not romfs_idx.is_file():
            print(f"[lift] Building PS5 .nup RomFS & DLC indexes -> {ps5_nup_path} ...", flush=True)
            sys.path.insert(0, str(ROOT / "nx2"))
            import nup  # type: ignore
            n = nup.Nup(str(game_path))
            try:
                found = nup.wonder_titles(n)
                if not found:
                    raise SystemExit("Not a Switch 2 Edition Wonder .nup")
                base_title, dlc_title = found[0], found[1] if len(found) > 1 else None
                base_entries = nup.index_entries(n, base_title)
                dlc_entries = nup.index_entries(n, dlc_title) if dlc_title else None
                heap_defs = ("System/HeapSize/Product.Nin_Ounce_NVN2.HeapDef.byml.zs",
                             "System/HeapSize/Default.Nin_Ounce_NVN2.HeapDef.byml.zs")
                has_base_heap = any(h in base_entries for h in heap_defs)
                has_dlc_heap = bool(dlc_entries) and any(h in dlc_entries for h in heap_defs)
                if dlc_entries and not has_base_heap and has_dlc_heap and "System/AocUpgradeVersion.txt" in dlc_entries:
                    print("[lift] Layering Switch 2 Edition add-on over base RomFS index!", flush=True)
                    base_entries = {**base_entries, **dlc_entries}
                romfs_idx.write_bytes(nup.encode_index(n, ps5_nup_path, base_entries))
                if dlc_entries:
                    dlc_idx.write_bytes(nup.encode_index(n, ps5_nup_path, dlc_entries))
                print(f"[lift] Indexed {len(base_entries)} base files + {len(dlc_entries or ())} DLC files.", flush=True)
            finally:
                n.f.close()
    elif game_path.is_dir():
        exefs_dir = game_path / "exefs" if (game_path / "exefs" / "main").is_file() else game_path
    else:
        raise SystemExit(f"Invalid --game path: {game_path}")

    lift_dir = work_dir / "lift"
    gen_dir = lift_dir / "sa" / "gen"
    done_mark = lift_dir / ".done"
    main_sha = hashlib.sha1((exefs_dir / "main").read_bytes()).hexdigest()
    if done_mark.is_file() and done_mark.read_text().strip() == main_sha and (gen_dir / "a64_table.c").is_file():
        print("[lift] Game already lifted.", flush=True)
    else:
        print(f"[lift] Lifting Switch 2 Edition Wonder ({exefs_dir}) with {lift_jobs} workers ...", flush=True)
        env = dict(os.environ, OOT_WORK=str(lift_dir), LONGSHOT_LIFT_JOBS=str(lift_jobs), PYTHONUTF8="1")
        subprocess.run(
            [sys.executable, "-u", str(ROOT / "nx2" / "lift.py"), "--standalone", "--write",
             "--exefs", str(exefs_dir), "--work", str(lift_dir)],
            cwd=str(ROOT),
            env=env,
            check=True,
        )
        if not (gen_dir / "a64_table.c").is_file() or not (lift_dir / "sa" / "image" / "image.bin").is_file():
            raise SystemExit("Lift did not produce expected outputs!")
        done_mark.write_text(main_sha)

    # Shader census from .nup
    shaders_bin = work_dir / "longshot_shaders.bin"
    if game_path.is_file() and game_path.suffix.lower() == ".nup" and not shaders_bin.is_file():
        print("[lift] Generating offline shader census (longshot_shaders.bin) ...", flush=True)
        # Create local host index temporarily pointing to local game_path so shader_census can read it
        host_idx_dir = work_dir / "host_idx"
        host_idx_dir.mkdir(parents=True, exist_ok=True)
        sys.path.insert(0, str(ROOT / "nx2"))
        import nup  # type: ignore
        n = nup.Nup(str(game_path))
        try:
            found = nup.wonder_titles(n)
            base_entries = nup.index_entries(n, found[0])
            dlc_entries = nup.index_entries(n, found[1]) if len(found) > 1 and found[1] else None
            heap_defs = ("System/HeapSize/Product.Nin_Ounce_NVN2.HeapDef.byml.zs",
                         "System/HeapSize/Default.Nin_Ounce_NVN2.HeapDef.byml.zs")
            if dlc_entries and not any(h in base_entries for h in heap_defs) and any(h in dlc_entries for h in heap_defs) and "System/AocUpgradeVersion.txt" in dlc_entries:
                base_entries = {**base_entries, **dlc_entries}
            nup.write_index(n, base_entries, str(game_path), str(host_idx_dir / nup.ROMFS_INDEX))
            if dlc_entries:
                nup.write_index(n, dlc_entries, str(game_path), str(host_idx_dir / nup.DLC_INDEX))
        finally:
            n.f.close()
        subprocess.run(
            [sys.executable, "-u", str(ROOT / "nx2" / "shader_census.py"),
             "--wonder-game", str(host_idx_dir), "--out", str(shaders_bin)],
            cwd=str(ROOT),
            check=True,
        )
        print(f"[lift] Shader census written: {shaders_bin} ({shaders_bin.stat().st_size >> 10} KiB)", flush=True)
    return gen_dir


def available_mb() -> int:
    try:
        for line in open("/proc/meminfo", encoding="utf-8"):
            if line.startswith("MemAvailable:"):
                return int(line.split()[1]) // 1024
    except OSError:
        pass
    return 8192


def build_game(kit_data: dict, work_dir: Path, jobs: int, force: bool) -> list[Path]:
    gen_dir = work_dir / "lift" / "sa" / "gen"
    rt64_dir = ensure_rt64(work_dir / "rt64", gen_dir)
    if not (gen_dir / "a64_table.c").is_file():
        raise SystemExit(f"Missing lifted code in {gen_dir}. Run --stage lift first.")

    sys.path.insert(0, str(ROOT / "nx2"))
    import split_giants  # type: ignore

    tf = expand_kit(kit_data["target_flags"])
    common = [
        str(CLANG),
        *tf,
        "-march=znver2",
        "-ffp-contract=off",
        "-DA64_HOST_BASE=0x1000000000ULL",
        "-fno-omit-frame-pointer",
        "-ffunction-sections",
        "-fdata-sections",
        "-g0",
        "-Wno-everything",
        "-I" + str(gen_dir),
        "-I" + str(rt64_dir),
        "-I" + str(ROOT / "third_party" / "a64-kit" / "rt"),
        "-I" + str(ROOT / "nx2" / "rt"),
        "-fno-strict-aliasing",
        "-mcx16",
        "-mllvm", "-rotation-max-header-size=0",
        "-mllvm", "-capture-tracking-max-uses-to-explore=5000",
        "-DA64_POLLING",
        "-DA64_WRITE_TRACK",
        "-DA64_MARK_BITMAP",
    ]
    cold_fl = common + ["-O1"]
    hot_fl = common + ["-O2"]

    obj_dir = work_dir / "obj" / "game"
    cut_dir = work_dir / "cut"
    obj_dir.mkdir(parents=True, exist_ok=True)
    cut_dir.mkdir(parents=True, exist_ok=True)

    chunks = sorted(p for p in gen_dir.glob("code_*.c"))
    others = [gen_dir / f for f in ("a64_table.c", "a64_hooks.c", "a64_suyu.c", "a64_stubs.c", "hos_image.c", "nvn2_exports.c")]

    # Estimate memory & compile heaviest first with memory-gated semaphore
    items: list[tuple[Path, Path, list[str], bool, int]] = []
    for p in chunks:
        sz_mb = p.stat().st_size / (1 << 20)
        is_hot = p.name.startswith("code_hot")
        est_mb = int(450 + sz_mb * (90 if is_hot else 55))
        items.append((p, obj_dir / f"game_{p.stem}.o", hot_fl if is_hot else cold_fl, True, est_mb))
    for p in others:
        sz_mb = p.stat().st_size / (1 << 20)
        is_opt = p.name == "a64_suyu.c"
        est_mb = int(400 + sz_mb * 25)
        items.append((p, obj_dir / f"game_{p.stem}.o", hot_fl if is_opt else cold_fl, False, est_mb))

    items.sort(key=lambda x: -x[4])
    lock = threading.Condition()
    in_flight_mb = [0]
    running_n = [0]
    max_mem_mb = max(3000, available_mb() - 2500)
    print(f"[game] Compiling {len(items)} lifted files (max {jobs} workers, memory gate ~{max_mem_mb} MiB)...", flush=True)

    def do_one(item: tuple[Path, Path, list[str], bool, int]) -> tuple[Path, int, str]:
        src, obj, fl, do_split, need_mb = item
        if not force and obj.is_file() and obj.stat().st_mtime >= src.stat().st_mtime:
            return obj, 0, ""
        with lock:
            while running_n[0] > 0 and (in_flight_mb[0] + need_mb > max_mem_mb or available_mb() < 1500):
                lock.wait(1.0)
            in_flight_mb[0] += need_mb
            running_n[0] += 1
        tmp_c: Path | None = None
        try:
            compile_src = src
            if do_split:
                raw = src.read_text(encoding="utf-8")
                split_txt, st = split_giants.split_text(raw, split_giants.PIECE_KB)
                if st["functions_split"]:
                    tmp_c = cut_dir / src.name
                    tmp_c.write_text(split_txt, encoding="utf-8", newline="\n")
                    compile_src = tmp_c
            p = subprocess.run(fl + ["-c", str(compile_src), "-o", str(obj)], capture_output=True, text=True)
            return obj, p.returncode, (p.stdout + p.stderr).strip()
        finally:
            if tmp_c and tmp_c.exists():
                tmp_c.unlink(missing_ok=True)
            with lock:
                in_flight_mb[0] -= need_mb
                running_n[0] -= 1
                lock.notify_all()

    t0 = time.time()
    objs: list[Path] = []
    failed = []
    done = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
        futs = [ex.submit(do_one, it) for it in items]
        for fut in concurrent.futures.as_completed(futs):
            obj, rc, out = fut.result()
            done += 1
            objs.append(obj)
            if rc != 0:
                failed.append((obj, out))
                print(f"[game] FAIL ({done}/{len(items)}) {obj.name} (rc={rc}):\n{out[-1500:]}", flush=True)
            elif done % 5 == 0 or done == len(items):
                print(f"[game] {done}/{len(items)} ({time.time() - t0:.1f}s, avail={available_mb()} MiB)", flush=True)
    if failed:
        sys.exit(1)
    print(f"[game] ALL {len(items)} lifted files compiled in {time.time() - t0:.1f}s!", flush=True)
    return objs


def write_rsp(path: Path, args: list[str]) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8") as f:
        for a in args:
            escaped = a.replace("\\", "/").replace('"', '\\"')
            f.write(f'"{escaped}"\n')
    return "@" + str(path)


def stage_link(kit_data: dict, work_dir: Path) -> Path:
    link_dir = work_dir / "link"
    link_dir.mkdir(parents=True, exist_ok=True)

    # Collect all compiled objects + kit's precompiled opus_*.o
    host_objs = sorted((work_dir / "obj" / "host").glob("*.o"))
    vk_objs = sorted((work_dir / "obj" / "vk").glob("*.o"))
    game_objs = sorted((work_dir / "obj" / "game").glob("*.o"))
    opus_objs = sorted((KIT_DIR / "obj").glob("opus_*.o"))
    if not host_objs or not vk_objs or not game_objs:
        raise SystemExit(f"Missing objects: host={len(host_objs)}, vk={len(vk_objs)}, game={len(game_objs)}")

    local_syms = list(kit_data.get("local_symbols", [
        "fnmatch", "isatty", "pthread_setname_np", "timegm", "syscall",
        "pipe2", "accept4", "posix_fadvise", "getpwuid", "umask",
    ])) + ["mkostemp", "dl_iterate_phdr"]
    local_map = link_dir / "local.map"
    local_map.write_text("{\n    local:\n" + "".join(f"        {s};\n" for s in local_syms) + "};\n", encoding="utf-8")

    elf = link_dir / "llvm-pie.elf"
    lk = kit_data["link"]
    stubs = [str(KIT_DIR / "lib" / "stubs" / n) for n in ("libSceAgc.so", "libSceAgcDriver.so")]
    sdk_lib = KIT_DIR / "sdk" / "target" / "lib"
    sdk_sos = sorted(str(p) for p in sdk_lib.glob("*.so"))
    static_libs = [str(KIT_DIR / "lib" / n) for n in ("libavcodec.a", "libswscale.a", "libavutil.a", "libdav1d.a", "libzstd.a")]
    # RADV's VideoOut WSI keeps the display's handle in a file-local struct (videoout_output, the handle at +0x10):
    # a copy of the archive with it made global lets host/ps5/hos_sdl_ps5.c wait on the display's real vblank
    radv_src = KIT_DIR / "lib" / "libvulkan_radeon.ps5.a"
    radv_copy = link_dir / "libvulkan_radeon.ps5.a"
    if not radv_copy.exists() or radv_copy.stat().st_mtime < radv_src.stat().st_mtime:
        objcopy = shutil.which("llvm-objcopy") or "llvm-objcopy"
        subprocess.run([objcopy, "--globalize-symbol=videoout_output", str(radv_src), str(radv_copy)], check=True)

    args = (
        ["-m", "elf_x86_64", "-pie", "--eh-frame-hdr", "-z", "max-page-size=0x4000", "-mllvm", "-emulated-tls"]
        + expand_kit(lk["script"])
        + expand_kit(lk["flags"])
        + [
            "--version-script", str(KIT_DIR / "link" / "native" / "app-symbols.map"),
            "--version-script", str(local_map),
            "--exclude-libs=ALL",
            "--gc-sections",
            "-e", "_start",
            f"-Map={link_dir / 'wonders.map'}",
            "-o", str(elf),
            str(KIT_DIR / "obj" / "app_crt.o"),
        ]
        + [str(p) for p in host_objs]
        + [str(p) for p in vk_objs]
        + [str(p) for p in game_objs]
        + [str(p) for p in opus_objs]
        + static_libs
        + stubs
        + [str(radv_copy) if Path(p).resolve() == radv_src.resolve() else p for p in expand_kit(lk["inputs"])]
        + ["--as-needed"]
        + sdk_sos
        + ["--hash-style=gnu"]
    )

    t0 = time.time()
    print(f"[link] Linking {len(host_objs)} host + {len(vk_objs)} vk + {len(game_objs)} game + {len(opus_objs)} opus objs ...", flush=True)
    subprocess.run([str(LLD), write_rsp(link_dir / "link.rsp", args)], check=True)

    exported = set((KIT_DIR / "link" / "exported.txt").read_text(encoding="utf-8").split())

    def undefined(kinds: tuple[str, ...]) -> list[str]:
        out = subprocess.run([str(LLVM_NM), "-D", "--undefined-only", str(elf)], capture_output=True, text=True, check=True).stdout
        return sorted({line.split()[1].split("@")[0] for line in out.splitlines() if len(line.split()) == 2 and line.split()[0] in kinds})

    weak = [s for s in undefined(("w", "v")) if s not in exported]
    if weak:
        print(f"[link] Pass 2: binding {len(weak)} undefined weak symbols to 0 ...", flush=True)
        subprocess.run([str(LLD), write_rsp(link_dir / "link2.rsp", args + [f"--defsym={s}=0" for s in weak])], check=True)

    bad_strong = [s for s in undefined(("U",)) if s not in exported]
    if bad_strong:
        print("[link] ERROR: Unexported strong dynamic imports:", " ".join(bad_strong[:30]), flush=True)
        sys.exit(1)

    print(f"[link] Linked cleanly: {elf} ({elf.stat().st_size >> 20} MiB in {time.time() - t0:.1f}s)", flush=True)
    return elf


def stage_package(work_dir: Path, out_dir: Path, model: str) -> Path:
    elf = work_dir / "link" / "llvm-pie.elf"
    if not elf.is_file():
        raise SystemExit("Run --stage link first.")
    app_dir = out_dir / TITLE_ID
    app_dir.mkdir(parents=True, exist_ok=True)
    stub_dir = KIT_DIR / "sdk" / "target" / "lib"
    eboot_elf = work_dir / "link" / "eboot.elf.new"
    eboot_bin = app_dir / "eboot.bin"

    print("[package] Running ps5-native-tool link + FSELF sign ...", flush=True)
    subprocess.run([
        str(PS5_NATIVE_TOOL), "link",
        "--in", str(elf), "--out", str(eboot_elf),
        "--stub-dir", str(stub_dir),
        "--stub", str(KIT_DIR / "lib" / "stubs" / "libSceAgc.so"),
        "--stub", str(KIT_DIR / "lib" / "stubs" / "libSceAgcDriver.so"),
        "--module-sdk", "0x02000009",
        "--companion-sdk", "0x08050001",
        "--file-name", "eboot.elf",
    ], check=True)
    subprocess.run([
        str(PS5_NATIVE_TOOL), "self", "--sign",
        "--in", str(eboot_elf), "--out", str(eboot_bin),
        "--magic", "0x1D3D154F",
    ], check=True)
    insp = subprocess.run([str(PS5_NATIVE_TOOL), "self", "--inspect", "--file", str(eboot_bin)], capture_output=True, text=True, check=True)
    print("[package] FSELF inspect:", insp.stdout.strip().splitlines()[-1] if insp.stdout.strip() else "ok", flush=True)

    # Copy libc.prx and base sce_sys template
    (app_dir / "sce_module").mkdir(exist_ok=True)
    (app_dir / "sce_sys").mkdir(exist_ok=True)
    shutil.copy2(KIT_DIR / "title" / "sce_module" / "libc.prx", app_dir / "sce_module" / "libc.prx")

    # Patch param.json for WondersPS5 (PPSA99201)
    profile = MODELS[model]
    param_src = KIT_DIR / "title" / "sce_sys" / "param.json"
    j = json.loads(param_src.read_text(encoding="utf-8-sig"))
    j["titleId"] = TITLE_ID
    j["conceptId"] = CONCEPT_ID
    j["contentId"] = CONTENT_ID
    j["attribute3"] = profile["attribute3"]
    j.setdefault("kernel", {})["flexibleMemorySize"] = 754974720
    loc = j.setdefault("localizedParameters", {"defaultLanguage": "en-US"})
    loc["defaultLanguage"] = "en-US"
    loc["en-US"] = {"titleName": TITLE_NAME}
    (app_dir / "sce_sys" / "param.json").write_text(json.dumps(j, indent=2) + "\n", encoding="utf-8", newline="\n")

    # Generate 512x512 icon0.png if missing
    icon_out = app_dir / "sce_sys" / "icon0.png"
    if not icon_out.is_file():
        from PIL import Image, ImageDraw  # type: ignore
        img = Image.new("RGB", (512, 512), (220, 28, 42))
        d = ImageDraw.Draw(img)
        d.ellipse((56, 56, 456, 456), fill=(250, 210, 40), outline=(255, 255, 255), width=12)
        d.text((125, 225), "WONDER PS5", fill=(20, 20, 40))
        img.save(icon_out)

    # Copy image.bin, shader census, and RomFS/DLC indexes
    shutil.copy2(work_dir / "lift" / "sa" / "image" / "image.bin", app_dir / "image.bin")
    if (work_dir / "longshot_shaders.bin").is_file():
        shutil.copy2(work_dir / "longshot_shaders.bin", app_dir / "longshot_shaders.bin")
    for idx_name in ("wondershot_romfs.idx", "wondershot_dlc.idx"):
        src_idx = work_dir / "indexes" / idx_name
        if src_idx.is_file():
            shutil.copy2(src_idx, app_dir / idx_name)

    # Copy or generate prompts/wonder_ext.ttf for DualSense button icons
    prompt_src = work_dir / "prompts" / "wonder_ext.ttf"
    if not prompt_src.is_file():
        prompt_src.parent.mkdir(parents=True, exist_ok=True)
        base_ttf = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
        cmd = [sys.executable, str(ROOT / "nx2" / "wonder_prompt_font.py"), "--out", str(prompt_src)]
        if Path(base_ttf).is_file():
            cmd += ["--base", base_ttf]
        subprocess.run(cmd, check=True)
    if prompt_src.is_file():
        (app_dir / "prompts").mkdir(exist_ok=True)
        shutil.copy2(prompt_src, app_dir / "prompts" / "wonder_ext.ttf")

    # Write PS5-tuned longshot_env.txt
    env_lines = [
        f"# WondersPS5 ({profile['name']}, {TITLE_ID})\n",
        "# Tuned defaults for Super Mario Bros. Wonder (Switch 2 Edition) on PS5 RADV NAVI21\n",
    ] + [f"{k}={v}\n" for k, v in sorted(profile["env"].items())]
    (app_dir / "longshot_env.txt").write_text("".join(env_lines), encoding="utf-8", newline="\n")

    # Ensure writable dirs exist
    for sub in ("cache", "cache/mesa-cache", "logs", "user"):
        (app_dir / sub).mkdir(parents=True, exist_ok=True)

    total_mb = sum(p.stat().st_size for p in app_dir.rglob("*") if p.is_file()) >> 20
    print(f"[package] Ready: {app_dir} ({total_mb} MiB total, profile={model}, attribute3={profile['attribute3']:#x})", flush=True)
    return app_dir


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--stage", choices=["host", "vk", "lift", "game", "link", "package", "all"], default="all")
    ap.add_argument("--game", default=os.environ.get("WONDERS_GAME", ""),
                    help="Path to your legal Super Mario Bros. Wonder Switch 2 Edition .nup dump (or set WONDERS_GAME)")
    ap.add_argument("--work", default=str(ROOT / "build" / "ps5"))
    ap.add_argument("--out", default=str(ROOT / "out"))
    ap.add_argument("--model", choices=sorted(MODELS), default="base")
    ap.add_argument("--ps5-nup", default=PS5_NUP_PATH)
    ap.add_argument("--jobs", type=int, default=max(2, (os.cpu_count() or 4) - 2))
    ap.add_argument("--game-jobs", type=int, default=4)
    ap.add_argument("--lift-jobs", type=int, default=4)
    ap.add_argument("--force", action="store_true")
    args = ap.parse_args()
    kit_data = load_kit()
    work_dir = Path(args.work).resolve()
    out_dir = Path(args.out).resolve()

    if args.stage in ("host", "all"):
        build_host(kit_data, work_dir, args.jobs, args.force)
    if args.stage in ("vk", "all"):
        build_vk(kit_data, work_dir, args.jobs, args.force)
    if args.stage in ("lift", "all"):
        if not args.game:
            raise SystemExit("Pass --game /path/to/game.nup (or set WONDERS_GAME) for --stage lift/all")
        stage_lift(Path(args.game).resolve(), work_dir, args.lift_jobs, args.ps5_nup)
    if args.stage in ("game", "all"):
        build_game(kit_data, work_dir, args.game_jobs, args.force)
    if args.stage in ("link", "all"):
        stage_link(kit_data, work_dir)
    if args.stage in ("package", "all"):
        stage_package(work_dir, out_dir, args.model)


if __name__ == "__main__":
    main()
