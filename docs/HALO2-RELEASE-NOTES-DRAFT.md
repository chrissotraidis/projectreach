# HaloPad + Halo 2 — Release Notes

> See [docs/HALO2-LICENSING.md](HALO2-LICENSING.md) for the MIT / GPL-3.0-or-later / Apache-2.0 / LGPL-2.1 component boundaries.

## What's New

- **Halo 2 (Original Xbox, 2004 retail) Edition:**
  - Appears as a third edition card (**Halo 2**) on HaloPad's launch picker beside **Halo: Combat Evolved (Xbox)** and **Halo Custom Edition (PC)**, with a **Display: Widescreen 16:9 | Classic 4:3** selector (defaults to 16:9) and a live **Fill Screen** toggle in **⋯**.
  - Import your own original Xbox (2004) retail Halo 2 disc image (`.iso` or `.xiso`, no title updates). HaloPad verifies the retail `default.xbe` SHA-256 (`03215919...`), checks Halo 2 map build `02.09.27.09809` and map checksums, and copies `default.xbe`, `maps/` (including `maps/fonts/`), and `bink/` into `Documents/Halo 2` via atomic exclusive publish.
  - Rejects Halo: Combat Evolved discs, title-updated or other Halo 2 builds, Halo 2 Windows/PC discs, wrong `default.xbe` hashes, missing required files, truncated images, and non-Xbox files with distinct, actionable error messages.
  - Keeps Halo 2 saves isolated in `Documents/Halo 2/save` and automatically backs up player saves (`save/u`, excluding transient scratch caches) to `Documents/Halo 2/Save Backups/` before any engine pin update.
  - Powered by [`kirklandsig/halo2-decompiled`](https://github.com/kirklandsig/halo2-decompiled) (GPL-3.0-or-later, pinned in `config/halo2-engine.lock.json`) compiled ahead of time to native Apple ARM64 with **zero JIT**, **zero runtime `PROT_EXEC`**, and **zero `posix_spawn` symbols** (direct-threaded, register-resident, zero-spill NEON vertex evaluator verified bit-exact with `0` mismatches across >450M vertices + native Apple Silicon guest memory/string wrappers + host-only global bias elision), rendered via **MoltenVK 1.4.2** (Apache-2.0) on Metal (locked 30 FPS across all 15 Campaign missions, all 12 Multiplayer maps, 2-player co-op, and full-detail 4-player split-screen on Apple Silicon, `0` differing pixels vs software reference).
  - Includes a minimal **LGPL-2.1-or-later** FFmpeg 7.1.1 build (`libavcodec` + `libavutil`, ~1.1 MB, strictly `bink`, `binkaudio_dct`, `binkaudio_rdft`, `wmav2` decoders, zero GPL) built automatically by `scripts/halo2/build-ffmpeg-apple.sh` so Bink intro films (`intro_60.bik`) and Halo 2's WMA soundtrack play natively alongside CoreAudio SFX across macOS, iPadOS, and iOS.
  - Shares HaloPad's touch overlay (`HPOverlay` with direct 1:1 sub-pixel touch aiming via `HALO2_PORT_WINDOW_MOUSE_AIM=1`), 4-controller `GCController` split-screen with native **`CoreHaptics` dual-motor rumble**, Mac Catalyst keyboard/mouse (`GCMouse`, sub-pixel mouse accumulation, F12 pointer lock with modal-alert unlock), **System Link…** multiplayer (auto LAN discovery + manual peer IPs via `PORT_ONLINE_BROADCAST`, verified Host + Client live Slayer match), true iOS/iPadOS background thread + AudioQueue parking (~0.3–1.7% CPU), and `⋯` menu (**System Link…**, live **Fill Screen**, **Switch Edition**, **About**, **Diagnostics**).
  - Built and cached automatically by `scripts/builder/build.sh --xbox-only` / `--xbox`, PadMint (`padmint.json`), and GitHub Actions (`halopad-player-build.yml`, `halopad-build.yml`) whenever `llvm@22` and `lld@22` are installed.

## Unchanged Editions

- **Halo: Combat Evolved (Xbox)** (`config/xbox-engine.lock.json`, OpenCE 410 + ANGLE Metal) and **Halo Custom Edition (PC)** remain untouched and continue to use their own data and save folders.

## Remaining Validation

- Physical iPhone/iPad testing and final signing verification before any public release tag. Mac Catalyst and iPad Pro / iPhone 17 Pro Simulators are verified end-to-end with Chris's retail disc.
