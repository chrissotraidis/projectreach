# HaloPad + Halo 2 Licensing Summary (For Chris's Decision)

This document summarizes the license boundaries for Halo 2 integration in HaloPad. It is a technical inventory for Chris's release decision, not legal advice.

## Component Licenses

| Component | License | Repo / Binary boundary |
| --- | --- | --- |
| **HaloPad** (`chrissotraidis/projectreach`) | **MIT** ([LICENSE](../LICENSE)) | All code committed to this repository (importers, UIKit/Metal shell, AOT translator, LLVM passes, build scripts) is original HaloPad code. |
| **halo2-decompiled** (`kirklandsig/halo2-decompiled`) | **GPL-3.0-or-later** (`ref/halo2-decompiled/LEGAL.md`) | Fetched locally into ignored `ref/halo2-decompiled/` via `config/halo2-engine.lock.json`. **Zero upstream source is committed to `projectreach`.** |
| **MoltenVK** (`molten-vk` 1.4.2) | **Apache-2.0** (`/opt/homebrew/Cellar/molten-vk/1.4.2/LICENSE`) | Translates Halo 2's Vulkan rendering commands to Apple Metal. Apache-2.0 is compatible with both MIT and GPL-3.0-or-later (notice/license text must accompany distributed binaries). |
| **FFmpeg** (minimal Bink/WMA decoder, `config/halo2-ffmpeg.lock.json`) | **LGPL-2.1-or-later** (`scripts/halo2/build-ffmpeg-apple.sh`, verified by configure) | Built unchanged from pinned FFmpeg 7.1.1 release tarball (`--disable-everything`, only `bink`, `binkaudio_dct`, `binkaudio_rdft`, `wmav2`, zero GPL), bundled as dynamic dylibs (Mac Catalyst) or dynamic `.framework`s (iOS) with `Notices/FFmpeg-LGPL-2.1.txt`. |
| **Halo 2 retail disc assets & `default.xbe`** | Proprietary (Microsoft / Bungie / 343 Industries) | Never committed, bundled, or distributed. Supplied solely by the player's own 2004 retail original Xbox disc and copied locally into `Documents/Halo 2`. |

## GPL-3.0-or-later vs. MIT Analysis

1. **Source repository (`chrissotraidis/projectreach`):**
   - Keeping HaloPad's own files MIT-licensed is valid as long as no `halo2-decompiled` GPL-3.0 code is copied into `projectreach`. HaloPad's passes (`port/halo2/pass/`), translator (`scripts/halo2/translate.py`), disc importer (`port/halo2/h2_xiso.c`), and Apple host (`port/halo2/h2_apple_*.{c,m}`) remain independent HaloPad source files; only the tiny 1-line patch (`port/patches/halo2-macos-log-back-stub.patch`) touches an upstream file when building the upstream reference app.
2. **Compiled personal builds (local Mac / sideloaded iOS):**
   - MIT and Apache-2.0 are both one-way compatible with GPL-3.0-or-later.
   - Under HaloPad's existing **personal-build boundary** (`docs/XBOX-ENGINE.md`), players build the app themselves on their own Mac (or their own GitHub Actions fork) and never redistribute the resulting `.app` / `.ipa`. Personal private builds incur no GPL redistribution obligations.
3. **If binaries containing Halo 2 are ever distributed publicly:**
   - The combined HaloPad + `halo2-decompiled` binary as a whole would be distributed under **GPL-3.0-or-later** (corresponding source for HaloPad + exact pinned `halo2-decompiled` commit + MoltenVK Apache-2.0 notices + any bundled FFmpeg source/configuration).
   - **Apple App Store / TestFlight caveat:** GPLv3's anti-DRM / installation-information clauses conflict with Apple App Store DRM terms; distributing a GPLv3 binary through the App Store is generally incompatible without separate rights clearance. Sideloaded personal builds and local Mac builds avoid App Store DRM.
   - **Rights / provenance boundary:** Just as `halo2-decompiled/LEGAL.md` states, GPL-3.0 covers only the contributors' recreated source and grants no license to Halo 2's trademarks or game assets.

## Decisions Required From Chris Before Any Publication

1. Confirm whether Halo 2 remains **personal-build only** (matching OpenCE's boundary) or if public binary distribution is ever planned (which would require GPL-3.0-or-later compliance and Corresponding Source hosting).
2. Confirm whether films/music should use **no bundled FFmpeg** (skip/optional user-provided libraries), a **minimal LGPL FFmpeg build** (`port/library/film_decoder_build.sh`), or **Homebrew's GPL FFmpeg** (personal builds only).
3. Confirm whether HaloPad's `Notices` bundle should include MoltenVK's Apache-2.0 license and `halo2-decompiled`'s GPL-3.0 notice for local builds.
