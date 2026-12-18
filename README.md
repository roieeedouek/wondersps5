<p align="center">
  <img src="assets/branding/wondersps5-banner.png" alt="WondersPS5 — Native PS5 Recompilation • 4K 120 FPS • VRR" width="100%" />
</p>

# WondersPS5

Native PlayStation 5 static recompilation of **Super Mario Bros. Wonder — Nintendo Switch 2 Edition** (`+ Meetup in Bellabel Park`, Title ID `PPSA99201`), built on the Wondershot / Longshot AArch64-to-x86-64 static recompiler and RADV Vulkan 1.4 backend.

> **Legal Notice:** This repository and its releases contain open-source runtime, renderer, and build scripts **only**. No copyrighted game binaries, `eboot.bin`, RomFS/DLC assets, lifted C code, shaders, or encryption keys are included. You must supply your own legally dumped Nintendo Switch 2 Edition `.nup`.

## Verified Performance on Real PS5 Hardware (Base PS5 `CFI-1216A`)

| Mode | Internal Render & Output | Sustained Gameplay FPS | GPU Time / Frame | VRAM Usage |
| --- | --- | --- | --- | --- |
| **4K 120 Hz (Default)** | **3840×2160 @ 119.88 Hz** | **119.8–120.0 FPS** (real-time step; scripted events auto-lock to 60.0 FPS) | **2.7–3.0 ms** (~35% GPU load) | **3.9 / 7.8 GB** |
| **1440p 60 Hz** | **2560×1440 @ 59.94 Hz** | **59.9–60.0 FPS** (**0 frames > 22 ms** across 6,600 gameplay frames) | **1.5–1.6 ms** | **3.4 / 7.8 GB** |

### PS5-Specific Engineering Highlights
- **True Native 4K @ 120 FPS + VRR-ready output:** `VK_KHR_display` selects `3840x2160 @ 119.88 Hz` (`attribute3 = 0x140040`, `sceVideoOutConfigureOutput(..., 15)`), with automatic render-target pool scaling (`HOS_OUTPUT_RES=3840x2160`) and Wondershot real-time stepping (`HOS_FPS_MAX=120`).
- **Zero-stutter PS5 UFS I/O pipeline:**
  - Enabled batched 250 ms asynchronous background logging (`log_main`) on `__PROSPERO__`, eliminating synchronous UFS log stalls on `Presentation Thread`, `sead::MainThread`, and `AudioFrameworkThread`.
  - Offloaded `texture_ahead::save_drawn` to the background worker pool (`jobs_push`) with a flat snapshot outside `ahead_mu` (eliminated periodic 39–48 ms `frames % 300` UFS stalls).
  - Gated `% 600` VMA heap statistics dumps behind `RX_VK_LOG_HEAP_STATS` and deferred pipeline note/state `fflush()` to clean shutdown.
  - Zstd-compressed program cache (`RX_VK_PROGRAM_CACHE_ZSTD=1`) to avoid PS5 UFS large-file write cliffs (~2.8 s warm boot with 0 ms runtime shader translation).
- **PS5 64 GiB GPU page-table & direct memory integration:** Remapped global-memory page windows (`0x400000000` + 10 GiB heap, `0xf00000000` + 4 GiB top-down) and wired `sceKernelGetDirectMemorySize()` (12,016 MiB base / 13,232 MiB Pro).
- **Full Switch 2 Edition + Bellabel Park DLC** read directly in-place from a single `.nup` at `/data/wonders-ps5/game.nup` (36,842 base + 26,449 DLC files).
- **Native DualSense & Audio:** Up to 4 players via `libScePad` with rumble, generated PlayStation button prompt font (`prompts/wonder_ext.ttf`), persistent saves under `/app0/user/save/`, and 48 kHz stereo `libSceAudioOut`.
- **Autonomous Input Replay Utility:** [scripts/ps5_replay.py](scripts/ps5_replay.py) supports deterministic frame-accurate recording and replay on PS5 for regression benchmarking.

## Enabling VRR on PS5 (Recommended for 4K 120 Hz)
RADV's PS5 `VK_KHR_display` WSI submits FIFO flips inside the native 119.88 Hz HDMI 2.1 container. For tear-free hardware VRR (48–120 Hz) across occasional 113–118 FPS spikes and 60 FPS cutscene transitions, enable in PS5 system settings:
- **Settings → Screen and Video → Video Output → 120 Hz Output → Automatic**
- **Settings → Screen and Video → Video Output → VRR → Automatic**
- **Apply to Unsupported Games → On**

## Prerequisites (Linux / WSL2 x86-64)
1. **PS5 Homebrew SDK (`ps5-kit-v1`)** from [`Cloudiny/dkb-ps5-recomp` releases](https://github.com/Cloudiny/dkb-ps5-recomp/releases/tag/ps5-kit-v1), extracted to `~/ps5-kit` (or point `PS5_KIT_ROOT` to its directory).
2. **Python 3** virtual environment (`.venv`) with dependencies installed:
   ```bash
   python3 -m venv .venv
   .venv/bin/pip install -r requirements.txt lz4 numpy capstone unicorn zstandard Pillow fonttools
   ```
3. Your own legal Switch 2 Edition `.nup` dump.

## Building
```bash
# Full pipeline: host runtime -> Vulkan renderer -> extract & lift -> compile lifted game -> link -> package
.venv/bin/python -u ps5/build_wonders_ps5.py --stage all \
  --game "/path/to/Super Mario Bros Wonders Switch 2 Edition.nup" \
  --model base   # or --model pro for PS5 Pro (attribute3=0x8540040)
```

Individual stages (`--stage host|vk|lift|game|link|package`) are incremental and cached in `build/ps5/`.

## Deploying to PS5
1. Copy your `.nup` dump to `/data/wonders-ps5/game.nup` on the PS5.
2. Upload the packaged homebrew directory `out/PPSA99201/` to `/data/homebrew/PPSA99201/`.
3. Register `/data/homebrew/PPSA99201` (e.g., via nullfs / homebrew launcher) and launch **Super Mario Bros. Wonder PS5** (`PPSA99201`).

## Configuration (`/data/homebrew/PPSA99201/longshot_env.txt`)
| Variable | Default | Description |
| --- | --- | --- |
| `HOS_PS5_DISPLAY` | `3840x2160` | Display scanout mode (`1920x1080`, `2560x1440`, `3840x2160`) |
| `HOS_OUTPUT_RES` | `3840x2160` | Internal game render resolution (`1920x1080`, `2560x1440`, `3840x2160`) |
| `HOS_PS5_HZ` | `120` | Display refresh rate (`60` for 59.94 Hz, `120` for 119.88 Hz) |
| `HOS_FPS_MAX` | `120` | Frame rate cap (`60` or `120`) |
| `RX_VK_TEX_MAX_DIM` | `4096` | Maximum texture dimension (`2048` or `4096`) |
| `RX_VK_PROGRAM_CACHE_ZSTD` | `1` | Zstd-compressed program cache (strongly recommended on PS5 UFS) |
| `HOS_PS5_CPU` | `0` | Set to `1` to log 5-second CPU & DMEM telemetry |

*(Want locked 60 FPS on a 60 Hz display? Set `HOS_PS5_HZ=60` and `HOS_FPS_MAX=60` in `longshot_env.txt`.)*

## Credits & License
- Built on **Wondershot / Longshot** and **PS5_Longshot / `ps5-kit-v1`** ([`Cloudiny/dkb-ps5-recomp`](https://github.com/Cloudiny/dkb-ps5-recomp)), with reference to [`vfjoo888/SuperWonders`](https://github.com/vfjoo888/SuperWonders) and [`iHaiDeeZ/SMW`](https://github.com/iHaiDeeZ/SMW).
- Licensed under **GPL-3.0** (see [LICENSE](LICENSE)).
