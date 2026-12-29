# HaloPad + Halo 2 — Local Draft Release Notes (H11)

> **Draft only — local on `codex/halopad-halo2`.** Nothing is published, tagged, or released until Chris approves licensing (`docs/HALO2-LICENSING.md`) and final validation completes.

## What's New

- **Halo 2 (Original Xbox, 2004 retail) Edition:**
  - Appears as a third edition card (**Halo 2**) on HaloPad's launch picker beside **Halo: Combat Evolved (Xbox)** and **Halo Custom Edition (PC)**.
  - Import your own original Xbox (2004) retail Halo 2 disc image (`.iso` or `.xiso`, no title updates). HaloPad verifies the retail `default.xbe` SHA-256 (`03215919...`), checks Halo 2 map build `02.09.27.09809` and map checksums, and copies `default.xbe`, `maps/` (including `maps/fonts/`), and `bink/` into `Documents/Halo 2` via atomic exclusive publish.
  - Rejects Halo: Combat Evolved discs, title-updated or other Halo 2 builds, wrong `default.xbe` hashes, missing required files, truncated images, and non-Xbox files with distinct, actionable error messages.
  - Keeps Halo 2 saves isolated in `Documents/Halo 2/save` and automatically backs them up to `Documents/Halo 2/Save Backups/` before any engine pin update.
  - Powered by [`kirklandsig/halo2-decompiled`](https://github.com/kirklandsig/halo2-decompiled) (GPL-3.0-or-later, pinned in `config/halo2-engine.lock.json`) compiled ahead of time to native Apple ARM64 with **zero JIT** (`HALO2_PORT_VERTEX_CODE=0`, zero runtime `PROT_EXEC` code loading) and rendered via **MoltenVK** (Apache-2.0) on Metal.
  - Shares HaloPad's touch overlay (`HPOverlay`), `GCController` support, Mac Catalyst keyboard/mouse (`GCMouse`, F12 pointer lock), and `⋯` menu (**Switch Edition**, **About**, **Diagnostics**).
  - CoreAudio sound effects and voices work out of the box. Bink intro films and WMA music tracks require FFmpeg (`libavcodec`), which is intentionally left unbundled pending licensing review (`docs/HALO2-LICENSING.md`); without it, films and WMA music are skipped cleanly without affecting gameplay.

## Unchanged Editions

- **Halo: Combat Evolved (Xbox)** (`config/xbox-engine.lock.json`, OpenCE 410 + ANGLE Metal) and **Halo Custom Edition (PC)** remain untouched and continue to use their own data and save folders.

## Open Decisions Before Publishing

- Review GPL-3.0-or-later vs. MIT licensing implications, MoltenVK (Apache-2.0), and optional FFmpeg (`libavcodec` for Bink films + WMA music) in [docs/HALO2-LICENSING.md](HALO2-LICENSING.md).
- Confirm physical iPad/iPhone device sign-off (Mac Catalyst and iPad/iPhone Simulators are verified end-to-end with Chris's retail disc).
