# HaloPad + Halo 2 — Local Draft Release Notes (H11)

> **Draft only — local on `codex/halopad-halo2`.** Nothing is published, tagged, or released until Chris approves licensing (`docs/HALO2-LICENSING.md`) and final validation completes.

## What's New

- **Halo 2 (Original Xbox, 2004 retail) Edition:**
  - Appears as a third edition card (**Halo 2**) on HaloPad's launch picker beside **Halo: Combat Evolved (Xbox)** and **Halo Custom Edition (PC)**, with a **Display: Widescreen 16:9 | Classic 4:3** selector (defaults to 16:9) and a live **Fill Screen** toggle in **⋯**.
  - Import your own original Xbox (2004) retail Halo 2 disc image (`.iso` or `.xiso`, no title updates). HaloPad verifies the retail `default.xbe` SHA-256 (`03215919...`), checks Halo 2 map build `02.09.27.09809` and map checksums, and copies `default.xbe`, `maps/` (including `maps/fonts/`), and `bink/` into `Documents/Halo 2` via atomic exclusive publish.
  - Rejects Halo: Combat Evolved discs, title-updated or other Halo 2 builds, wrong `default.xbe` hashes, missing required files, truncated images, and non-Xbox files with distinct, actionable error messages.
  - Keeps Halo 2 saves isolated in `Documents/Halo 2/save` and automatically backs up player saves (`save/u`, excluding transient scratch caches) to `Documents/Halo 2/Save Backups/` before any engine pin update.
  - Powered by [`kirklandsig/halo2-decompiled`](https://github.com/kirklandsig/halo2-decompiled) (GPL-3.0-or-later, pinned in `config/halo2-engine.lock.json`) compiled ahead of time to native Apple ARM64 with **zero JIT** (zero runtime `PROT_EXEC` code loading, cached-plan register-resident bit-exact batched-NaN NEON vertex evaluator verified 0 mismatches across ~192M vertices), rendered via **MoltenVK** (Apache-2.0) on Metal with triple-buffered presentation and fast-path Vulkan recording (locked 30 FPS across all 15 Campaign missions, all 12 Multiplayer maps, and full-detail 4-player split-screen on Apple Silicon, `11.08 ms` CPU / `5.16 ms` vertex on 4P Coagulation with `SPLIT_SCREEN_DETAIL=1`, 0 differing pixels vs software reference).
  - Includes a minimal **LGPL-2.1-or-later** FFmpeg build (`libavcodec` + `libavutil`, ~1.1 MB, strictly `bink`, `binkaudio_dct`, `binkaudio_rdft`, `wmav2` decoders, zero GPL) built automatically by `scripts/halo2/build-ffmpeg-apple.sh` so Bink intro films (`intro_60.bik`) and Halo 2's WMA soundtrack play natively alongside CoreAudio SFX across macOS, iPadOS, and iOS.
  - Shares HaloPad's touch overlay (`HPOverlay` with direct 1:1 touch/mouse look via `HALO2_PORT_WINDOW_MOUSE_AIM=1`), 4-controller `GCController` split-screen with native **`CoreHaptics` dual-motor rumble**, Mac Catalyst keyboard/mouse (`GCMouse`, F12 pointer lock with modal-alert unlock), **System Link…** multiplayer (auto LAN discovery + manual peer IPs via `PORT_ONLINE_BROADCAST`, verified Host + Client live Slayer match), true iOS/iPadOS background thread + AudioQueue parking (~0.3–1.7% CPU), and `⋯` menu (**System Link…**, live **Fill Screen**, **Switch Edition**, **About**, **Diagnostics**).
  - Built and cached automatically by `scripts/builder/build.sh --xbox-only` / `--xbox` whenever `llvm@22` and `lld@22` are installed.

## Unchanged Editions

- **Halo: Combat Evolved (Xbox)** (`config/xbox-engine.lock.json`, OpenCE 410 + ANGLE Metal) and **Halo Custom Edition (PC)** remain untouched and continue to use their own data and save folders.

## Open Decisions Before Publishing

- Review GPL-3.0-or-later vs. MIT licensing implications, MoltenVK (Apache-2.0), and optional FFmpeg (`libavcodec` for Bink films + WMA music) in [docs/HALO2-LICENSING.md](HALO2-LICENSING.md).
- Confirm physical iPad/iPhone device sign-off (Mac Catalyst and iPad/iPhone Simulators are verified end-to-end with Chris's retail disc).
