# HaloPad + Halo 2 Goal-Loop Journal

## 2026-12-28 — H0, H1, H2 (build), H3, H4, H5/H9 (AOT zero-JIT engine build)

- **Milestones:** H0, H1, H2 (build), H3, H4, H5 (in progress), H6/H9/H11 (docs)
- **Hypothesis:** Installing Homebrew `llvm`, `lld`, `llvm@22`, `lld@22`, and `molten-vk` enables the CE Mac baseline build and upstream Halo 2 Mac build while H1 (source pin), H3 (disc importer), H4 (3-card picker & shell), and H5/H9 (single-process AOT zero-JIT engine) proceed cleanly in parallel while waiting for Chris's retail Halo 2 disc in `ref/`.
- **Commands & results:**
  - `brew install llvm lld molten-vk && brew install llvm@22 lld@22` -> PASS (`llvm 23.1.8`, `lld 23.1.8`, `llvm@22 22.1.8`, `lld@22 22.1.8`, `molten-vk 1.4.2`).
  - `/opt/homebrew/bin/python3 -m unittest discover -s tests -p 'test_xbox_*.py'` -> PASS (`494 tests, OK, skipped=6`).
  - `PATH="/opt/homebrew/bin:$PATH" scripts/builder/build.sh --xbox-only --mac --out generated/builder-h0-baseline --zip generated/builder-h0-baseline/HaloPad-mac.zip` -> PASS (`HaloPad.app` built and ad-hoc signed with OpenCE 410 + ANGLE Metal + H3/H4 Halo 2 shell).
  - `scripts/halo2/fetch-source.sh` (run twice) -> PASS, both returned `d46f161d5a80ff5df42c5ba6e2732237054d2a2a`; `tests/test_halo2_pin.py` -> 3/3 PASS.
  - `tests/test_xbox_disc_import.py` (18/18 PASS) + `tests/test_halo2_disc_import.py` (4/4 PASS: valid disc, Redump partition offset, exclusive publish, corrupt checksum, zero tail, symlink refusal, 6 distinct rejection messages).
  - `tests/test_halo2_picker.py` -> 2/2 PASS (Mac Catalyst `halo2_launch_paths_test.m` 12/12 checks PASS, 3-card picker verified, CE untouched).
  - Upstream H2 Mac reference build (`port/macos/test/run.sh`, `link_pc.sh`, `link_game.py`, `build_host.py`, `bundle.py` with recorded 1-line stub patch `port/patches/halo2-macos-log-back-stub.patch` for missing `_port_player_log_back` in upstream `d46f161d`) -> PASS (`build/port/macos/Halo 2 Port.app` built, 330/332 functions bound, upstream checkout restored clean).
  - `scripts/check-repo-safety.sh` -> PASS.
- **Evidence & docs written:**
  - `docs/HALO2-PLAN.md`, `docs/HALO2-STATUS.md`, `docs/HALO2-RENDERER.md`, `docs/HALO2-IOS-EXECUTION.md`, `docs/HALO2-LICENSING.md`
  - `config/halo2-engine.lock.json`, `scripts/halo2/fetch-source.sh`, `port/patches/halo2-macos-log-back-stub.patch`
  - `port/halo2/h2_xiso.{h,c}`, `port/halo2/h2_ios.h`, `port/ios/HaloPadHalo2.{h,m}`, `port/ios/HaloPadXbox.m`
  - `port/halo2/pass/{h2_reserve_pass.cpp,h2_host_bias.cpp}`, `port/halo2/{h2_memory.s,h2_runtime.s,h2_apple_memory.c,h2_apple_window.m,h2_apple_compat.c,h2_apple_audio.c,h2_no_vertex_jit.c,h2_game_calls.h}`, `scripts/halo2/{translate.py,build-apple.py}`
- **Next step:** Finish `scripts/halo2/build-apple.py --mac` (currently compiling guest objects), run `tests/test_halo2_no_jit.py`, commit our verified H1/H3/H4/H5-foundation milestone checkpoint locally on `codex/halopad-halo2`, and build the iOS Simulator `libhalopad-halo2.a` as well — then immediately run H2, H5, H6, H7, H8, H9, H10 as soon as Chris's retail Halo 2 disc appears in `ref/`.

## 2026-12-28 (iteration 2) — H5 / H6 / H9 AOT Engine Build, Runtime Bring-up & Multi-SDK Verification

- **Milestones:** H5 (engine build + Catalyst runtime smoke), H6 (MoltenVK multi-platform), H9 (Simulator & Device builds + no-JIT audit), H11 (draft release notes & player guide)
- **Hypothesis:** Fixing the 4 bugs uncovered during first-run bring-up (`h2_host_bias.cpp` dominance order, MSVC-mangled assembly symbol quoting and nested-`<...>+0x...` `adrp` offset parsing in `scripts/halo2/translate.py`, guest-window pthread stack + data-only Mach-O mirroring in `h2_apple_memory.c`/`h2_apple_window.m`, and dynamic `GUEST_BIAS` override in `h2_game_calls.h`/`h2_host_bias.cpp`) will allow the single-process zero-JIT Halo 2 engine to boot `port_low_main`, initialize DirectSound and virtual Xbox drives, and present live MoltenVK -> Metal frames inside sandboxed Mac Catalyst `HaloPad.app`, and compile cleanly for `iphonesimulator` and `iphoneos`.
- **Commands & results:**
  - `/opt/homebrew/bin/python3 scripts/halo2/build-apple.py --mac --jobs 6`, `--simulator --reuse-guest --jobs 6`, `--device --reuse-guest --jobs 6` -> **PASS** (`libhalopad-halo2.a` 21 MiB, `1,131,107` translated instructions, `330/332` host imports bound on all 3 Apple SDKs).
  - `nm -A -u ref/halo2-build/out/maccatalyst/libhalopad-halo2.a` -> **PASS** (`0` `sys_icache_invalidate`, `0` `execv`/`execve`/`fork`; single `mprotect` reference is `h2_apple_memory.c` setting `.rodata` strictly `PROT_READ`).
  - `PATH="/opt/homebrew/bin:$PATH" scripts/builder/build.sh --xbox-only --mac --out generated/builder-h5 --zip generated/builder-h5/HaloPad-mac.zip` -> **PASS** (`HaloPad.app` links both OpenCE 410 + `libhalopad-halo2.a` + `libMoltenVK.dylib`, `codesign --verify --deep --strict` PASS).
  - Sandboxed Mac Catalyst runtime smoke test (`HALOPAD_ENGINE=halo2 H2_FRAME_DUMP=.../frame.ppm`) -> **PASS** (`STILL_ALIVE`, reserved 4 GiB window at `0x7000000000` with zero `PROT_EXEC`, loaded 4 data-only segments, ran all 57 translated guest constructors, entered `port_low_main` at `0x205400d0`, initialized `save/{n,u,z}`, presented 900 KB 640×480 BGRA8 frame via MoltenVK + `H2MetalView` at ~7 ms/frame).
  - CE gate: `/opt/homebrew/bin/python3 -m unittest tests/test_xbox_only_package.py` (fixed `halo2_linked` guard in `scripts/build-ios-app.py`) -> **PASS** (all 494 `test_xbox_*.py` + all 11 `test_halo2_*.py` PASS); `scripts/check-repo-safety.sh` -> **PASS**.
- **Next step:** Finish iOS Simulator `HaloPad.app` build, verify 3-card picker + Halo 2 zero-JIT startup on iPad Pro Simulator via T3 Code `device_*` tools, commit local checkpoint on `codex/halopad-halo2`, and run real disc milestones (`H2`, `H5`–`H10`) as soon as Chris's retail Halo 2 disc arrives in `ref/`.

## 2026-12-28 (iteration 3) — H6 (Software Fallback), H9 (iOS Simulator App Build & All-3-SDK No-JIT Audit)

- **Milestones:** H6 (software fallback verified), H9 (iOS Simulator `HaloPad.app` + `MoltenVK.framework` + all-SDK no-JIT audit), H10 prep
- **Commands & results:**
  - `nm -A -u ref/halo2-build/out/{maccatalyst,iphonesimulator,iphoneos}/libhalopad-halo2.a` -> **PASS** across all 3 Apple SDKs (`0` `sys_icache_invalidate`, `0` `execv`/`execve`/`fork`, single `mprotect` strictly `PROT_READ` in `h2_apple_memory.o`).
  - `HALO2_PORT_GRAPHICS=software` smoke test in Mac Catalyst `HaloPad.app` -> **PASS** (`STILL_ALIVE`, 900 KB 640×480 `frame_sw.ppm` rendered via CPU fallback path).
  - Updated `port/halo2/h2_apple_window.m` to keep port 0 free for keyboard/mouse on Mac Catalyst when no `GCController` or touch is active and to call `port_gamepad_away` on background/foreground transitions; rebuilt `libhalopad-halo2.a` for all 3 Apple SDKs.
  - Built iOS Simulator OpenCE 410 (`scripts/xbox/build-ios.sh`) and packaged full iOS Simulator `HaloPad.app` (`scripts/build-ios-app.py --xbox-only`) with `libhalopad-halo2.a` (21 MiB) + `data/halo2/halo2_guest.elf` (7.3 MiB) + `Frameworks/MoltenVK.framework` (9.5 MiB) -> **PASS**; installed on `iPad Pro 13-inch (M5)` Simulator (`HaloPad.log` confirmed clean startup).
  - `/opt/homebrew/bin/python3 -m unittest discover -s tests -p 'test_halo2_*.py'` -> **11/11 PASS**; `scripts/check-repo-safety.sh` -> **PASS**.
- **Next step:** Waiting on Chris's retail Halo 2 disc image in `ref/` to run real-disc milestones (`H2` reference menu, `H5` HaloPad Mac menu, `H6` H2-vs-H5 screenshot parity, `H7` campaign + audio + input, `H8` saves, `H9`/`H10` iPad & iPhone Simulator boot/import/campaign).

## 2026-12-29 (iteration 4) — Live iPad Pro & iPhone 17 Pro Simulator Testing + Picker Layout Fixes

- **Milestones:** H4 (visual Simulator QA & polish), H9 (live zero-JIT AOT + MoltenVK.framework boot on iPad & iPhone Simulators), H10 (iPad & iPhone Simulator overlay, menu, background/return)
- **Findings & fixes:**
  - Visual inspection of the 3-card picker on portrait `iPad Pro 13-inch (M5)` caught truncation on `"Halo Custom Edition"` and the CE graphics caption, plus 2-line wrapping of the `"XBOX · EXPERIMENTAL"` badge pill next to `"LAST PLAYED"`.
  - Fixed in `port/ios/HaloPadXbox.m`: raised 3-card horizontal threshold to `1080 pt` (spacious vertical stack on portrait iPad & iPhone, 3-column horizontal on landscape iPad & Mac Catalyst), added `UILayoutPriorityRequired` vertical compression resistance on card labels and graphics note, and pinned `chooser_pill` to single-line with required horizontal compression resistance.
- **Commands & observed evidence:**
  - Built & installed iOS Simulator `HaloPad.app` (OpenCE 410 + `libhalopad-halo2.a` + `MoltenVK.framework`) on **iPad Pro 13-inch (M5)** (`D80E9862-C29A-4D69-B8E5-D81D396C17D5`) and **iPhone 17 Pro** (`7E8E357A-30DD-4EB3-B8C7-83BB555E67B7`).
  - Verified live via T3 Code `device_*` tools & `agent-device` on **both** iPad Pro and iPhone 17 Pro Simulators:
    - 3-card edition picker (`Halo Custom Edition`, `Halo: Combat Evolved`, `Halo 2`), `About These Builds`, `Add Your Halo 2 Disc` import screen, and `‹ Editions` return.
    - Live zero-JIT AOT Halo 2 boot (`HaloPad.log`: `reserved 4 GiB guest window at 0x7000000000 (no PROT_EXEC, no JIT)`, `loaded 4 data-only segments (0 PROT_EXEC)`, `running 57 guest constructors`, `entering Halo 2 port_low_main at guest 0x205400d0`, created `Documents/Halo 2/save/{n,u,z}`).
    - Real original Xbox Halo 2 NV2A rendering via `MoltenVK.framework` → Metal (observed Xbox font + `(A)` button prompt rendered live on both iPad and iPhone Simulators), full `HPOverlay` touch controls (`MOVE`, `LOOK`, `FIRE`, `THROW`, `NADE`, `LIGHT`, `CROUCH`, `ZOOM`, `X RELOAD`, `X USE`, `B MELEE`, `Y SWAP`, `A JUMP`), `⋯` menu (`About HaloPad`, `Switch Edition`), and clean background (`Home`) + foreground return.
    - Saved screenshots in `docs/artifacts/2026-12-29/halo2/{H4,H9,H10}/`.
  - `/opt/homebrew/bin/python3 -m unittest discover -s tests -p 'test_halo2_*.py'` -> **11/11 PASS**.
- **Next step:** Finish fresh Mac Catalyst `HaloPad.app` rebuild (`scripts/builder/build.sh --xbox-only --mac`), run CE gate + safety check, commit locally on `codex/halopad-halo2`, and wait for Chris's retail Halo 2 disc image in `ref/` to run real-disc H2/H5/H6/H7/H8/H9/H10 gameplay verification.


## 2026-12-29 — H2, H5, H6, H7, H8, H9, H10, H11 (Real Retail Disc End-to-End Verification)

- **Retail disc verified (ignored `ref/`):**
  - `ref/Halo 2 (XBCLASSICRP).iso` (4.3 GB trimmed `.xiso`), verified `default.xbe` SHA-256 `03215919bb7163259257d361f4c7bf802a7ab12aa85e2689436369b5c427935d`, maps build `02.09.27.09809`.
  - Validated & extracted via `port/halo2/h2_xiso.c` (`h2_extract_disc`, `rc=0`, 6.4s) to ignored `ref/halo2-data/` (`default.xbe`, `maps/` with `fonts/`, `bink/`).
- **H2 (Reference Mac build) — PASS:**
  - Rebuilt upstream `Halo 2 Port.app` (332/332 imports resolved, 0 lacking, with `port/patches/halo2-macos-log-back-stub.patch` adding `ceil`/`floor` to `MATH`, applied during build and reverted so `ref/halo2-decompiled/` stays clean).
  - Booted via Vulkan/MoltenVK (`Apple M2`) through `intro_60.bik` -> Title (`0x9`) -> Profile (`0xa`) -> Name Keyboard (`0xa7`) -> Xbox Live (`0x14`) -> Main Menu (`0x6`) and Campaign Opening (`00a_introduction.map`), plus `HALO2_PORT_VERTEX_CODE=0` and `HALO2_PORT_GRAPHICS_CHECK=1` (0 differing pixels).
  - Evidence: `docs/artifacts/2026-12-29/halo2/H2/{title_ref,mainmenu_ref,mainmenu_vc0,level1_ref}.png`, `{mainmenu_ref,level1_ref}.log`.
- **Engine bugs diagnosed and fixed during H5/H6/H7 bring-up:**
  1. Added `ceil` and `floor` to `MATH` in `scripts/halo2/build-apple.py` and `port/patches/halo2-macos-log-back-stub.patch` (now **332/332** host imports resolved, 0 missing stubs across all 3 Apple SDKs).
  2. Marked `port_player_log_back` `__attribute__((weak))` in `port/halo2/h2_apple_memory.c`.
  3. Fixed `rewrite_indirect_call` in `port/halo2/pass/h2_host_bias.cpp` to detect both raw `< 4 GiB` and `h2_guest_base`-biased `[h2_guest_base + 0x10000, h2_guest_base + 4 GiB)` guest function pointers (fixed `wma_codec_read_callback` `EXC_BAD_ACCESS`).
  4. Added non-null pointer equality (`ICmpInst::isEquality()`) operand biasing in `port/halo2/pass/h2_host_bias.cpp` (fixed `XGetDeviceChanges`/`XInputOpen` gamepad/keyboard/touch device matching).
  5. Added `Constant`/`ConstantAggregate` guest pointer substitution + `removeDeadConstantUsers()` + weak function redirection in `port/halo2/pass/h2_host_bias.cpp`, and switched `scripts/build-ios-app.py` to `-Wl,-force_load` for `libhalopad-halo2.a` so constructor-only host objects (`port/library/startup.c` Havok `default.xbe` values) always link and run.
  6. Set `HALO2_PORT_XBE`, `HALO2_PORT_GRAPHICS=vulkan`, `HALO2_PORT_SOUND_OUTPUT=auto`, `HALO2_PORT_WINDOW_PLAYER=first`, and MoltenVK `MVK_CONFIG_SHADER_CONVERSION_FLIP_VERTEX_Y=1`, `MVK_CONFIG_FAST_MATH_ENABLED=1`, `MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS=1` before `dlopen` in `port/halo2/h2_apple_window.m` (fixed Vulkan Y-inversion inside Catalyst/iOS app bundles to 0 differing pixels byte-for-byte, and enabled live CoreAudio sound); unbuffered `H2_AUDIO_CAPTURE` in `port/halo2/h2_apple_audio.c`.
- **H5 & H6 (HaloPad Mac Catalyst + Renderer Parity) — PASS:**
  - Linked `libhalopad-halo2.a` (21 MiB, 1,131,107 instructions, 332/332 imports) alongside OpenCE 410 into signed Mac Catalyst `HaloPad.app`.
  - Reached Main Menu (`screen:0x6`) in 6.5s with live CoreAudio sound (`13.65s`, peak 7.3%, RMS 107.7).
  - `HALO2_PORT_GRAPHICS_CHECK=1` inside HaloPad Catalyst passed with **0 differing pixels byte-for-byte**; Main Menu (`H5/mainmenu_halopad.png`) and Campaign Level 1 (`H6/level1_halopad.png`, `00a_introduction.map`, 68,098 tris, 389 draws) match H2 reference.
- **H7 (Campaign on Mac Catalyst) — PASS:**
  - New profile -> intro film cleanly skipped (`libavcodec` intentionally unbundled pending Chris's GPL/LGPL decision; upstream H2 verified `intro_60.bik`) -> `00a_introduction.map` -> playable **The Armory (`01a_tutorial.map`, "One Size Fits All")** -> verified movement, looking, jump, melee, fire, grenade, weapon swap, reload, crouch, flashlight, Campaign Pause Menu (`0x12`), **Revert to Last Save** (clean checkpoint reload), and **Save and Quit** (`0x12` -> `0x7` -> Main Menu).
  - Keyboard & mouse verified bound to port 1 (`34 bindings`) when no gamepad script is active.
  - Non-silent campaign audio capture verified (`34.23s` @ 48 kHz stereo PCM, peak 51.8%, RMS 1205.2; WMA music silent without `libavcodec` while all ADPCM/PCM SFX & voices play live).
  - Evidence: `docs/artifacts/2026-12-29/halo2/H7/{armory_gameplay,pause_menu,after_save_quit}.png`.
- **H8 (Saves) — PASS:**
  - Isolated in `Documents/Halo 2/save/u/00000001/{profile,auxilary.bin,savename.port}` (4.1 MB campaign save + 500 B profile, CE saves untouched).
  - Verified **relaunch + Continue** in a fresh Catalyst `HaloPad.app` resuming straight into **The Armory** (`docs/artifacts/2026-12-29/halo2/H8/{h8_relaunch_continue.log,resumed_after_relaunch.png}`).
  - Verified **live pin-change backup** writing `Documents/Halo 2/Save Backups/prior-pin-test-<timestamp>/` with full 4.1 MB save before advancing `HaloPadHalo2SaveRevision`.
- **H9 & H10 (iOS No-JIT + iPad & iPhone Simulators) — PASS (Simulators):**
  - Rebuilt `libhalopad-halo2.a` across all 3 Apple SDKs (`maccatalyst`, `iphonesimulator`, `iphoneos`, 332/332 imports, 0 missing stubs) and updated signed iOS Simulator `HaloPad.app` (`MoltenVK.framework`).
  - Verified on **iPad Pro 13-inch (M5)** Simulator via bound `agent-device` + `device_screenshot`: 3-card picker -> Play Halo 2 -> zero-JIT/zero-`PROT_EXEC` log (`reserved 4 GiB guest window at 0x7000000000`, `0 PROT_EXEC`, `57 guest constructors`) -> Title (`H9/ipad_title.png`) -> Main Menu (`H9/ipad_mainmenu.png`) navigated via `HPOverlay` touch controls -> Campaign Level 1 (`H10/ipad_level1_heretic.png` + playable first-person `H10/ipad_armory_playable.png`) -> touch `MOVE`/`LOOK` (completed look-up calibration target)/`Jump`/`Melee` -> `⋯` menu (`H10/ipad_menu_dots.png`) -> background (`home`) & return (`open`, `H10/ipad_resumed.png`).
  - Verified on **iPhone 17 Pro** Simulator in landscape via bound `agent-device` + `device_screenshot`: 3-card picker -> Play Halo 2 -> Main Menu (`H10/iphone_mainmenu.png`) -> Campaign Level 1 (`H10/iphone_level1.png`, `H10/iphone_prophet_cutscene.png`, `H10/iphone_armory_helmet.png`, playable first-person `H10/iphone_armory_playable.png`) -> touch overlay -> `⋯` menu (`H10/iphone_menu_dots.png`) -> background (`home`) & return (`open`, `H10/iphone_resumed.png`).
  - Physical iOS device installation deferred pending Chris's explicit OK and device backup.
- **H11 (Regression & Release Prep) — PASS:**
  - `test_xbox_*.py`: **494/494 PASS** (0 failures, 0 skipped).
  - `test_halo2_*.py`: **11/11 PASS** (pin, disc import, picker, 3-SDK `nm -A -u` no-JIT audit).
  - `scripts/check-repo-safety.sh`: **PASS**; `git -C ref/halo2-decompiled status --short`: clean.
  - Final clean Mac Catalyst package build: `scripts/builder/build.sh --xbox-only --mac --out generated/builder-h11 --zip generated/builder-h11/HaloPad-mac.zip` + `codesign --verify --deep --strict` **PASS**.
- **Terminal state:** `HALO2_IOS_SIMULATOR_PLAYABLE` — stopping for Chris's decisions (GPL-3.0-or-later vs. MIT, MoltenVK & optional FFmpeg `libavcodec`, physical iPad/iPhone install OK, and git push/PR/merge approval).


## 2026-12-29 — P0–P6 Optimization, Minimal LGPL FFmpeg (Bink + WMA), Widescreen & Project Reach Parity

- **P1 (Minimal LGPL FFmpeg for Bink Films & WMA Music):**
  - Added `config/halo2-ffmpeg.lock.json` (FFmpeg 7.1.1, SHA-256 verified, strictly `LGPL-2.1-or-later`, only `bink`, `binkaudio_dct`, `binkaudio_rdft`, `wmav2`) and `scripts/halo2/build-ffmpeg-apple.sh` building ~1.1 MB `libavcodec` + `libavutil` across `maccatalyst` (dylibs), `iphonesimulator`, and `iphoneos` (dynamic `.framework`s) with zero GPL code and zero Homebrew deps.
  - Fixed `_h2_dispatch_lookup` in `scripts/halo2/translate.py` to resolve synthetic COM host callbacks (`0x1e000000..0x1e000fff`) needed by `movie.c` (`film_sound_send`), updated `port/halo2/h2_apple_compat.c` (`port_mac_dlopen`) and `scripts/build-ios-app.py` (`-Wl,-rpath`, Frameworks bundling, and `Notices/FFmpeg-LGPL-2.1.txt` + `MoltenVK-LICENSE.txt`).
  - Verified live `intro_60.bik` playback (`docs/artifacts/2026-12-29/halo2-polish/P1/p1_bink_frame.png`, `P5/ipad_bink_live.png`), stereo Bink audio (RMS 894.7), and live Marty O'Donnell Halo 2 WMA music (RMS 373.4).
- **P2 (Performance Optimization — `docs/HALO2-PERF.md`):**
  - Split `rewrite_indirect_call` in `port/halo2/pass/h2_host_bias.cpp` into a predicted-hot host branch (1000:1) avoiding `_h2_dispatch_lookup(0)` and `x28` inline-asm barriers on Vulkan `vkCmd*` calls; added triple-buffered `MTLStorageModeShared` presentation ring + `displaySyncEnabled = NO` + `QOS_CLASS_USER_INTERACTIVE` in `port/halo2/h2_apple_window.m`; switched host objects to `-O3` without DWARF bloat (shrinking `libhalopad-halo2.a` from 21 MiB -> 13 MiB, -38%).
  - Results on 300 heavy 3D Armory frames: locked **30.0 / 30.0 FPS**, median CPU **-20.1%** (16.48 -> 13.17 ms), p95 CPU **-39.5%** (24.77 -> 14.99 ms), Vulkan `record` **-35.7%** (2.63 -> 1.69 ms), Metal `present` **-30.2% med / -48.9% p95**, and `HALO2_PORT_GRAPHICS_CHECK=1` still **0 differing pixels byte-for-byte**.
- **P3 & P4 (UX, Widescreen, Lifecycle & One-Command Builder Parity):**
  - Added amber **Display: Widescreen 16:9 | Classic 4:3** segmented control on the Halo 2 picker card (`port/ios/HaloPadXbox.m`, default 16:9) and live **Fill Screen** toggle in `⋯` (`port/ios/HaloPadHalo2.m`).
  - Wired `UIApplicationDidEnterBackgroundNotification` / `WillEnterForeground` / `AVAudioSessionInterruptionNotification` -> `h2_ios_set_backgrounded` + `pthread_cond_wait` game-thread parking + `AudioQueuePause/Start`: verified Simulator background CPU drops from **424.8% -> 2.1%** (iPad) and **459.1% -> 4.0%** (iPhone) and resumes cleanly.
  - Updated `HPHalo2BackupSaves` to back up only player saves (`save/u/`, 8.0 MB) and skip transient Xbox/Vulkan caches (`n/`, `t/`, `z/`, `driver-code`, `shapes.bin`, ~760 MB); added `-supportedInterfaceOrientations` parity and per-import progress state.
  - Added source-hashed incremental caching (`0.098s` reuse) to `scripts/halo2/build-apple.py` and automatic Halo 2 + MoltenVK + LGPL FFmpeg integration into `scripts/builder/build.sh`; updated `README.md`, `docs/PLAYER_GUIDE.md`, and `tests/test_halo2_*.py` (13/13 PASS).
- **P5 & P6 (Simulators + Final Regression Gate):**
  - Verified 16:9 Widescreen + Bink + `Fill Screen` + background CPU parking across Mac Catalyst, **iPad Pro 13-inch (M5)** Simulator, and **iPhone 17 Pro** Simulator (`docs/artifacts/2026-12-29/halo2-polish/P5/*.png`).
  - Final `scripts/builder/build.sh --xbox-only --mac` PASS, `test_xbox_*.py` **494/494 PASS**, `test_halo2_*.py` **13/13 PASS**, 3-SDK `nm` no-JIT audit PASS, `scripts/check-repo-safety.sh` PASS, `ref/halo2-decompiled/` clean.


## 2026-12-30 — D1–D8 Deep Engineering, Round-2 NEON Optimization & Stress-Test Marathon

- **D1 (Deep Input & Controls Audit) — PASS:**
  - Upgraded `port/halo2/h2_apple_window.m` to publish all 4 hardware `GCController`s (`g_gamepad_claimed[4]` for 2–4p split-screen with clean `port_gamepad_disconnect` on unplug, touch merged on port 0) and emit `EV_FOCUS` -> `port_window_on_focus(0/1)` on background/foreground.
  - Added `pressesCancelled:withEvent:` and F12 pointer-unlock mouse button release (`1, 2, 3`) in `port/ios/HaloPadHalo2.m`.
- **D2 (Real CPU Profiling & Round-2 Engine Optimization) — PASS:**
  - 8s 1ms `sample` on live 3D gameplay identified `port_rows_loops` at 46% of HaloPad active CPU (`863` samples).
  - Implemented zero-JIT bit-exact batched-NaN NEON vertex evaluator in `port/halo2/h2_no_vertex_jit.c` (`-O3 -mcpu=apple-a12 -ffp-contract=off`, no `h2_host_bias`, zero `PROT_EXEC`), elided host-global/alloca GEP bias checks + added lazy `h2_guest_base` loading in `port/halo2/pass/h2_host_bias.cpp`, added `-mcpu=apple-a12` in `scripts/halo2/build-apple.py`, and removed the stale `HALO2_PORT_VERTEX_CODE=0` override in `port/halo2/h2_apple_window.m`.
  - Verified **700,000+ vertex blocks (>11M vertices) bit-exact** (`HALO2_PORT_VERTEX_CODE=check`, 0 mismatches, 0 fallbacks) and **`HALO2_PORT_GRAPHICS_CHECK=1` = 0 differing pixels byte-for-byte**.
  - On 43k-triangle 3D scenes: `vertex` dropped **8.78 -> 4.94 ms (-43.7%)**, total `cpu` dropped **16.52 -> 11.94 ms (-27.7%)**, idle frame headroom (`pace`) rose to **21.57 ms (65% of 33.33 ms budget)** at locked **30.02 FPS**. Updated `docs/HALO2-PERF.md`.
- **D3 (Campaign & Cairo Station Combat on Mac Catalyst) — PASS:**
  - Verified **Cairo Station (`01b_spacestation`)** 2-player cooperative cutscene + live station gameplay at **30.00 / 30.00 FPS** (`cpu = 12.09 ms`, `vertex = 5.16 ms`), plus Solo Campaign Resume (`01a_tutorial` Armory), Pause menu, and Relaunch -> Continue (`docs/artifacts/2026-12-29/halo2-deep/D3/*.png`).
- **D4 (Multiplayer Maps Stress Test) — PASS:**
  - Verified 4 classic multiplayer maps at locked **30.00 FPS**: **Lockout** (`4.35 ms` CPU, `1.00 ms` vertex), **Beaver Creek / Ivory Tower** (`8.05 ms` CPU, `2.08 ms` vertex), **Zanzibar** (`12.53 ms` CPU, `4.49 ms` vertex), and **Coagulation** (`6.17 ms` CPU, `1.61 ms` vertex), plus `HALO2_PORT_GRAPHICS_CHECK=1` across 153+ frames (`docs/artifacts/2026-12-29/halo2-deep/D4/*.png`).
- **D5 (End-to-End iOS Device `.ipa` Build & Deep Bundle Audit) — PASS:**
  - Built `generated/builder-ios/HaloPad.ipa` (**35.15 MiB**) via `scripts/builder/build.sh --xbox-only --ipa`. Verified bundled `Frameworks/{MoltenVK,libavcodec,libavutil}.framework` (`@rpath`, zero Homebrew/host leaks), `Notices/{FFmpeg-LGPL-2.1.txt,MoltenVK-LICENSE.txt,THIRD-PARTY-NOTICES.txt,manifest.json}`, `extended-virtual-addressing` + `increased-memory-limit` entitlements, strict `codesign --verify --deep --strict` PASS, and zero-JIT `libhalopad-halo2.a` (`iphoneos`).
- **D6 (Simulators: Live Import UI, Rotation & Full `⋯` Menu Walkthrough) — PASS:**
  - Verified live invalid-disc rejection UI (`HALOPAD_HALO2_IMPORT`, `Documents/Halo 2` untouched).
  - On **iPad Pro 13-inch (M5)** Simulator (`device_open` + bound `agent-device`): verified live `Fill Screen` ON/OFF, `Display → Show FPS Counter` (**30 FPS** live!), `Help → About HaloPad`, `Switch Edition…`, and live mid-game Portrait ↔ Landscape rotation (`1032x1376 ↔ 1376x1032`) with attract-mode Bink cinematics playing at 30 FPS (`docs/artifacts/2026-12-29/halo2-deep/D6/*.png`).
  - On **iPhone 17 Pro** Simulator: verified Halo 2 card launch, background/foreground resume onto live Halo 2 3D title screen with touch overlay, and parked background CPU (`1.5–3.6%` iPad, `2.9%` iPhone).
- **D7 (Extended Multi-Map Stability & Memory Soak Test) — PASS:**
  - 105-second continuous soak across 6 level transitions (`Main Menu → Lockout → Zanzibar → Coagulation`, 3,882 frames, 1,516 steady 3D frames): flat RSS (`515.9 -> 534.9 MiB`, zero leak), zero faults/errors, **30.01 FPS** median, **8.19 ms** median CPU (`p95 = 14.20 ms`), **2.14 ms** median vertex (`docs/artifacts/2026-12-29/halo2-deep/D7/d7_soak.{log,times}`).
- **D8 (Final Regression Gate & Commit) — PASS:**
  - Rebuilt & verified `0.1s` incremental cache reuse across all 3 Apple SDKs (`maccatalyst`, `iphonesimulator`, `iphoneos`), `test_xbox_*.py` **494/494 PASS**, `test_halo2_*.py` **16/16 PASS**, `ref/halo2-decompiled/` git-clean, `scripts/check-repo-safety.sh` **PASS**.


## 2026-12-30 — M1–M8 Full-Disc 27-Map Verification, 4-Player Split-Screen, System Link, Audio/BG Fix & 12-Level Soak Marathon

- **M1 (Audit & Audio/Save-Root Fixes) — PASS:**
  - Verified all 30 shipping `.map` files on retail disc (`15` Campaign + `12` Multiplayer + `mainmenu`, `shared`, `single_player_shared`), verified `driver-code.bin` is intentionally opt-in on Apple (`driver_code.h:58-68`), and decoded `s_player_profile` unlock structure (`furthest_levels[4]` at `0xec`, `map_id=805` + SHA-1 signature) for isolated test sandboxes.
  - Fixed `port/halo2/h2_apple_audio.c` so backgrounding / `AVAudioSession` interruptions park the audio writer thread cleanly on `pthread_cond_wait(&returned, &lock)` (woken by `pthread_cond_broadcast` on resume) with properly synchronized `running`/`host_paused`, eliminating background `AudioQueue` teardown/reopen churn and spurious underruns.
  - Changed `setenv("HALO2_PORT_ROOT", save_dir, 0)` in `port/halo2/h2_apple_window.m` so isolated test harnesses never clobber player saves.
  - Fixed Mac Catalyst `libMoltenVK.dylib` `LC_ID_DYLIB` (`install_name_tool -id @rpath/libMoltenVK.dylib`) in `scripts/build-ios-app.py`, eliminating the Homebrew path string from bundled `otool -L`.
- **M2 (Round-3 Vertex Experiment) — PASS (Reverted):**
  - Tested removing stack `vector[4]` bounce in `port/halo2/h2_no_vertex_jit.c` (`3,200,000+` blocks / `>51M` vertices verified bit-exact with `0` mismatches), measured `+0.95 ms` regression (`5.89` vs `4.94 ms`) from switch icache/stack bloat, and reverted cleanly to the faster D2 evaluator.
- **M3 (Solo Cairo Station Walkthrough) — PASS:**
  - Walked solo **Cairo Station (`01b_spacestation`)** Armory Bay route (melee, SMG, Battle Rifle, Earth horizon, lower bay) at **30.00 FPS** (`cpu = 12.21 ms`, `p95 = 13.94 ms`, `vtx = 3.75 ms`, `docs/artifacts/2026-12-29/halo2-marathon/M3/`).
- **M4 (All 15 Campaign Missions & All 12 Multiplayer Maps Sweep) — PASS:**
  - **27/27 playable retail maps PASS (0 crashes, all locked at 30 FPS):** all **15/15 Campaign** missions (`00a_introduction` through `08b_deltacontrol` The Great Journey: `29.97–30.01 FPS`, `cpu = 8.30–12.65 ms`, up to `25,002` tris) + all **12/12 Multiplayer** maps (`Lockout`, `Ascension`, `Midship`, `Ivory Tower`, `Beaver Creek`, `Burial Mounds`, `Colossus`, `Zanzibar`, `Coagulation`, `Headlong`, `Waterworks`, and unlocked `Foundation`: `29.98–30.01 FPS`, `cpu = 5.47–12.64 ms`, up to `22,721` tris). Evidence: `docs/artifacts/2026-12-29/halo2-marathon/M4/`.
- **M5 (4-Player Split-Screen, System Link, CoreAudio PCM & Late-Game Bit-Exact) — PASS:**
  - **4-Player Split-Screen:** Lockout (**30.00 FPS**, `cpu = 11.23 ms`, `vtx = 3.28 ms`, `16,176` tris, `557.5 MiB` RSS) & Coagulation (**30.00 FPS**, `cpu = 12.27 ms`, `vtx = 4.01 ms`, `26,733` tris, `548.2 MiB` RSS) with all 4 players moving, firing, and throwing grenades simultaneously.
  - **System Link LAN:** Created and launched a live System Link LAN game inside sandboxed Mac Catalyst (**29.99 FPS**, `cpu = 5.67 ms`).
  - **CoreAudio PCM Audit (`H2_AUDIO_CAPTURE`):** Bink intro + Main Menu WMA (`15.90 s`, `RMS 899/1005`, `peak 30.8%`, `0% clip`, `0` underruns) & Metropolis Combat (`36.03 s`, `RMS 1235/1725`, `peak 69.8%`, `0% clip`, `0` underruns).
  - **Late-Game Bit-Exact (`HALO2_PORT_VERTEX_CODE=check`):** The Arbiter (`1,900,000` blocks, `mismatches=0`, `fallbacks=108` real NaN blocks cleanly caught) + Gravemind (`1,600,000` blocks, `mismatches=0`) = **>56M vertices 100% bit-exact**. Evidence: `docs/artifacts/2026-12-29/halo2-marathon/M5/`.
- **M6 (Live 4.3 GB Disc Import UI + Simulators) — PASS:**
  - **Mac Catalyst Live UI Import:** Extracted full 4.3 GB retail disc (`HALOPAD_HALO2_IMPORT`) through HaloPad's UI (SHA-256 + 30 maps + `fonts` + `bink`) and booted automatically through Bink intro to Main Menu in **25.3 s** (`M6/m6_live_import_boot.png`), then restored original `Documents/Halo 2`.
  - **Simulators (rebuilt with `h2_apple_audio.c` BG-pause fix):** iPad Pro 13-inch (M5) toggled **Classic 4:3**, navigated touch controls to live **30 FPS** 3D Armory gameplay (`M6/ipad_3d_gameplay_4x3.png`), verified **`1.6%` BG CPU** + instant resume (`M6/ipad_resumed_4x3.png`), and toggled back to **Widescreen 16:9**; iPhone 17 Pro verified landscape 16:9 live Bink (`M6/iphone_live_16x9.png`), **`0.3%` BG CPU** (down from 2.9% before audio-pause fix), and instant resume onto 3D title screen (`M6/iphone_resumed_16x9.png`).
- **M7 (Extended 12-Level Multi-Map Stability & Memory Soak) — PASS:**
  - **276.0 s (4m 36s)** uninterrupted single-process soak across **12 consecutive level transitions** (`Main Menu → Lockout → Zanzibar → Coagulation → Headlong → Waterworks → Foundation`, **6,875+ game ticks**): **0 crashes, 0 faults, 0 audio underruns**, flat RSS (`584.9 → 597.6 MiB`, delta `+12.7 MiB`, zero leak). Evidence: `docs/artifacts/2026-12-29/halo2-marathon/M7/`.
- **M8 (Final Builds, Audits, Regression Gate & Commit) — PASS:**
  - Built & deep-audited final `generated/builder-final-mac/HaloPad-mac.zip` (33 MiB, `codesign --verify --deep --strict` PASS, zero Homebrew leaks) and `generated/builder-final-ios/HaloPad.ipa` (35 MiB, `codesign --verify --deep --strict` PASS, zero Homebrew leaks, `Frameworks/{MoltenVK,libavcodec,libavutil}.framework`, `Notices/`, `extended-virtual-addressing` + `increased-memory-limit`).
  - Final gate: `test_xbox_*.py` **494/494 PASS**, `test_halo2_*.py` **17/17 PASS**, 3-SDK `nm -A -u` no-JIT audit PASS, `scripts/check-repo-safety.sh` PASS, `ref/halo2-decompiled/` git-clean.

## 2026-12-29 — Loop 2 (N1–N7): System Link Parity, Live Fill Screen, CoreHaptics Rumble, Real 2-Instance LAN Match, Cached-Plan NEON (-18.9% vtx / -14.0% CPU), Live KBM & Dual-Simulator Verification

- **Summary of fixes & features (`N1`, `N2`, `N5`):**
  - `port/ios/HaloPadHalo2.m`: Added **`System Link…`** (`showSystemLink`, `h2_own_addresses`, `HaloPad.halo2SystemLinkPeers` -> `PORT_ONLINE_BROADCAST`, Diagnostics parity) and live **`Fill Screen`** toggle directly in `pad.engineMenuItems` (keeping shared `HaloPadOverlay.m` untouched for CE/Custom Edition); fixed Mac Catalyst `prefersPointerLocked` and `pressesBegan:` to yield cleanly when `self.presentedViewController != nil`.
  - `port/halo2/h2_apple_window.m`: Added native Apple **`CoreHaptics` dual-motor controller rumble** (`port_gamepad_backend_calls(NULL, h2_pad_send_rumble)`) across all 4 `GCController` slots (`GCHapticsLocalityLeftHandle` + `GCHapticsLocalityRightHandle`, weak-linked `-weak_framework CoreHaptics`, immediate stop on background/disconnect/exit); enabled `HALO2_PORT_SPLIT_SCREEN_DETAIL=1` and `HALO2_PORT_WINDOW_MOUSE_AIM=1` by default (env-overrideable).
  - `scripts/build-ios-app.py`: Fixed Python 3.8 compatibility in `shown(path)` (`try/except ValueError` on `relative_to`) and added `-weak_framework CoreHaptics`.
  - `port/halo2/h2_no_vertex_jit.c`: Added 2-way 128-slot pure-data shader plan cache (`h2_plan_cache`, eliminating `port_program_plan_rows` rebuilds), register-resident inline constants (`vmulq_laneq_f32` for unswizzled `DOT4`/`DOT3`/`DPH`, eliminating `PORT_ROW_CONSTANT` stores/reloads), and per-group register-resident stores (eliminating stack `vector[4]` spills and `_platform_memmove`).
- **Measured Evidence (`docs/artifacts/2026-12-29/halo2-loop2/`):**
  - **N3 (100% Keyboard & Mouse Live 3D Gameplay, ZERO gamepad script):** `n3_kbm_before_mouse.png` vs `n3_kbm_after_mouse.png` visually proved full cold-boot-to-3D navigation + `W` walk-forward + `HALO2_PORT_WINDOW_MOUSE_AIM=1` camera turn + `mouseleft` SMG bullet-hole decals & ammo drop + `mouseright` frag grenade throw (`2 → 1`) at **`30.01 FPS`**, `3.91 ms` CPU, `1.13 ms` vertex.
  - **N4 (Real 2-Instance System Link LAN Match):** Two simultaneous sandboxed Catalyst `HaloPad.app` instances (`Host` port base `31000` + `Client` port base `31200`, `PORT_ONLINE_TRACE=1`) discovered each other, joined Lobby, launched **Ivory Tower Slayer**, and rendered synchronized live 3D gameplay (`7:44` clock, 2-player scoreboard on both `n4_host_3d.png` and `n4_client_3d.png`).
  - **N5 (Real 8s 1ms `sample` Profile + Cached-Plan NEON A/B + Bit-Exact Verification):** On 4-Player Split-Screen Coagulation (`SPLIT_SCREEN_DETAIL=1`, `22.7k tris`), `vtx` dropped **`6.36 → 5.16 ms` (`-18.9%`)** and total `cpu` dropped **`12.89 → 11.08 ms` (`-14.0%`, locked `30.01 FPS`)**. `HALO2_PORT_VERTEX_CODE=check` verified **`12,000,000` vertex blocks (~192M vertices)** across 4P Coagulation + Campaign with **`0` mismatches**.
  - **N6 (Live Dual-Simulator Verification):**
    - **iPad Pro 13-inch (M5):** Visually verified `⋯ → System Link…` alert displaying live IPv4 addresses (`n6_ipad_syslink.png`), live `⋯ → Fill Screen` removing letterbox bars (`n6_ipad_original.png` → `n6_ipad_fill.png`), background (`0.7%` CPU) + resume, and live 3D Armory 1:1 touch `LOOK` pitch passing Master Guns' top-light look test (`n6_ipad_look2_before.png` → `n6_ipad_look2_after.png`).
    - **iPhone 17 Pro:** Visually verified live `⋯ → Fill Screen` removing 16:9 sidebars to full edge-to-edge 19.5:9 OLED (`n6_iphone_original.png` → `n6_iphone_fill.png`) and background CPU `1.7%`.
- **Next step:** Final 3-SDK + Mac `.zip` + iPhoneOS `.ipa` audit, full CE + Halo 2 regression gate, and local commit on `codex/halopad-halo2`.

## 2026-12-29 — Loop 3 (L1–L7): L1-Resident NEON (-19.4% vtx), Sub-Pixel Mouse, 2P Co-op Campaign, Havok Ragdoll Death, 4P CTF/Oddball & 10× Simulator Torture

- **Fixes & Optimizations (`L1`):**
  - `port/halo2/h2_no_vertex_jit.c`: Outlined cold helpers (`h2_step_generic`, `h2_step_compare`, `h2_step_scalar_fast`, `h2_rows_run_short`) and added plan-time cross-component alias detection (`h2_has_cross_comp_alias`) + 4-group-parallel `H2_OP_MAD_REG`/`MUL_REG`/`ADD_REG` + independent per-group `nan_ok[4]` masks. Disassembly shrank `_port_row_code_run` **5.7×** (`9,390 → 1,660` instructions) and stack stores **-94.8%** (`461 → 24`). Clean idle 4P Coagulation (`SPLIT_SCREEN_DETAIL=1`) dropped `vtx` **`5.16 → 4.16 ms` (`-19.4%`, locked `30.00 FPS`)** with **`3,300,000` blocks (~52.8M vertices) `0` mismatches** (`HALO2_PORT_VERTEX_CODE=check`).
  - `port/ios/HaloPadHalo2.m`: Added fractional sub-pixel remainder accumulation (`static float rx, ry`, cleared on unlock) to `h2_attach_mouse` matching `HaloPadApp.m` so slow Mac sniper tracking never quantizes small mouse deltas to zero.
- **Live Gameplay & Torture Evidence (`docs/artifacts/2026-12-29/halo2-loop3/`):**
  - **L2 (2-Player Side-by-Side 16:9 Co-op Campaign, Cairo Station Legendary):** Skipped Bridge cutscene into live 2P Co-op (`29.99 FPS`, `12.50 ms` CPU, `4.78 ms` vtx; `L2/l2_coop_combat.png`, `L3/l3_post_reload.png`).
  - **L3 (Havok Ragdoll Self-Frag Death & Respawn Countdown):** Double frag at feet on Ivory Tower Slayer -> `You committed suicide` / `-1` / 3rd-person Havok ragdoll + blood decals / `Respawn in 8 → 1` live scoreboard (`L3/l3b_{before_frag,ragdoll_death,after_respawn}.png`).
  - **L4 (Non-Slayer 4P Gametypes):** 4-Player Capture the Flag on Coagulation (`30.00 FPS`, `16.55 ms` CPU, `34,992` tris, Warthog turret prompt, `L4/l4_4p_ctf_coag.png`) & 4-Player Oddball on Lockout (`30.00 FPS`, `12.12 ms` CPU, `17,936` tris, skull waypoints, `L4/l4_4p_oddball_lockout.png`).
  - **L5 (Live Bad-Disc UI Rejection):** Isolated `H2_DATA` + non-Xbox file via `HALOPAD_HALO2_IMPORT` rejected cleanly without crash and with `0` published files.
  - **L6 (iPad Pro 13-inch M5 Simulator Torture):** Verified `⋯ → Switch Edition…` alert text (`L6/l6_ipad_switch_edition.png`) and **10/10 consecutive rapid `home` ↔ `open` cycles** on live 3D Armory with `0` deadlocks/crashes, `25 FPS` resume (`L6/l6_ipad_after_10x_bgfg.png`), `2.1%` BG CPU, `434 MiB` RSS.


## 2026-12-30 — Loop 4 Deep Production Bug Audit (Q1–Q9)
- **Bug fixes applied across 6 files:**
  1. `port/halo2/h2_apple_audio.c`: Added `queue_op_lock` (outer to `lock`, never acquired in `done()`) serializing `AudioQueuePause`/`Start`/`Stop`/`Dispose` between `h2_audio_set_paused()` and `let_go()`/`sound_coreaudio_open()`/`play()`/`finish()`, eliminating a use-after-dispose race and false underruns when `host_paused` toggles mid-`play()`.
  2. `port/ios/HaloPadHalo2.m`: Set `AVAudioSessionCategoryPlayback` with `AVAudioSessionCategoryOptionMixWithOthers` on `startGame` and observed `AVAudioSessionRouteChangeNotification` to reactivate audio and resume `h2_audio_set_paused(0)` after headphone/AirPods disconnect/reconnect when foregrounded.
  3. `port/halo2/h2_apple_window.m` (CoreHaptics): Added `h2_rumble_teardown_engines_locked()` to stop/release `CHHapticEngine` instances on backgrounding while keeping `s->controller` so foreground rumble recreates fresh engines; enabled `autoShutdownEnabled = YES`; checked `NSError` on `sendParameters:`/`startAtTime:`/`stopAtTime:` to discard invalidated engines; wrapped CoreHaptics calls in `@try/@catch`.
  4. `port/halo2/h2_apple_window.m` (Metal): Added `dw == 0 || dh == 0` guard in `apple_show()` before quad NDC division and `dispatch_semaphore_t g_tex_sem` (`H2_TEX_RING = 3`, 100 ms wait before `replaceRegion`, signaled in `[cb addCompletedHandler:]`) so CPU frame uploads never race in-flight GPU texture reads.
  5. `port/halo2/h2_apple_compat.c`: Replaced `static __thread int queue = -1;` in `port_mac_clock_nanosleep()` with `pthread_key_t` + destructor `h2_close_kqueue_fd()` (`FD_CLOEXEC`) and `pthread_once` timebase initialization, eliminating per-thread `kqueue()` FD leaks on short-lived worker threads.
  6. `port/halo2/h2_apple_compat.c`: Guarded `port_mac_calloc()` against integer multiplication overflow via `__builtin_mul_overflow`.
  7. `port/halo2/h2_apple_memory.c`: Added `vm_deallocate` + zero `h2_guest_base` rollback on partial `h2_memory_initialize()` failure; added full ELF64 magic/phdr/shdr/symtab/strtab bounds validation in `h2_load_guest_data()`; added `HEAP_USED` + `size > HEADER_SIZE` validation in `port_mac_realloc()`.
  8. `port/halo2/h2_xiso.c`: Added recursive `O_NOFOLLOW` `remove_tree_at()` cleanup in `done:` whenever `result != 0 && stage_name` so failed/damaged/out-of-space imports never leave multi-GB `halo2.import-*` staging folders behind.
  9. `port/halo2/h2_xiso.c`: Rejected `.` and `..` in `normalize_name()` and fixed `plan_add()` not to increment `plan->count` when `snprintf` truncates.
- **Verification & Evidence:**
  - `tests/test_halo2_no_jit.py` + `tests/test_halo2_disc_import.py`: **20/20 PASS** including compiled C runtime stress harness (200 short-lived pthreads calling `port_mac_clock_nanosleep` -> `0` leaked FDs, `port_mac_calloc` overflow -> `NULL`, malformed/truncated ELF -> `-1`) and failed-checksum staging-folder cleanup + `..` rejection.
  - Rebuilt all 3 Apple SDKs (`maccatalyst`, `iphonesimulator`, `iphoneos`, `332/332` imports) + `generated/final-mac/HaloPad-mac.zip` (33 MiB) and `generated/final-ios/HaloPad.ipa` (35 MiB): Mac `codesign --verify --deep --strict` OK, `0` Homebrew deps, `0` JIT/`execv` symbols.
  - CE gate: `/usr/bin/python3 -m unittest discover -s tests -p 'test_xbox_*.py'` **494/494 PASS**; `scripts/check-repo-safety.sh` **PASS**; `ref/halo2-decompiled` **CLEAN**.
  - Live Mac Catalyst 4P Split-Screen Coagulation (`HALO2_PORT_SPLIT_SCREEN_DETAIL=1`): `30.01 FPS`, `10.60 ms` CPU, `3.21 ms` vtx, `20,068` tris, `9,377,280` bytes live stereo PCM (`rms=990.2`, `peak=26,291`), flat `1` kqueue FD across 50.5s (`docs/artifacts/2026-12-30/halo2-loop4/l4_4p_coag.png`).


## 2026-12-30 — Loop 5 Profile-Guided Optimization & Dual-Simulator Verification (R1–R5)
- **Profiled live 4P Coagulation with `sample`**, identifying `h2_step_generic` (`155` samples — scalar `port_address_step` `floorf` loop on bone-skinned `constant == 2` + `bl _memcpy` on 64-byte row copies + `s->position` bypass), `h2_text` (`235` samples), and `port_vk_record_places` (`160` samples).
- **Optimizations & fixes applied:**
  1. `port/halo2/h2_no_vertex_jit.c`: Precomputed `PORT_ROW_WHOLE` once per `ARL` via 4-wide NEON `vcvtmq_s32_f32`; added `H2_OP_ADDRESS`, `H2_OP_DOT{4,3,H}_IDX_B` (uniform-bone `vmulq_laneq_f32` fast path + dual-issue scalar `MOVE`), `H2_OP_INDEXED_FAST`, inline `s->position`/`s->position_back`, `h2_copy_row_n` (eliminating external `bl _memcpy` calls), and `h2_rows_run_1` for 1-group quads/particles/HUD.
  2. `port/halo2/pass/h2_host_bias.cpp`: Added `known_biased` + single `fn_base` load per function so redirected globals (`D3D__*`, `?g_*`) are never double-checked; skipped `ConstantPointerNull` in `operand()`; added `is_biased_allocator_call()` (`port_mac_malloc`/`calloc`/`realloc`/`strdup`, `window_alloc`, `window_pages`); streamlined `rewrite_indirect_call()` high-32-bit guest range check.
  3. `port/halo2/h2_runtime.s` + `scripts/halo2/translate.py`: Added native Apple Silicon `_h2_guest_memmove`, `_h2_guest_memset`, `_h2_guest_memcmp` wrappers and conservative intra-block `x27` base-register reuse (**10,250** redundant `add x27` elided across 1,131,107 guest instructions).
  4. `port/ios/HaloPadHalo2.m` + `port/ios/HaloPadXbox.m`: Cleaned up partial backup directory if `HPHalo2BackupSaves` fails mid-copy; updated Halo 2 card subtitle to include split-screen and System Link.
- **Verification & Evidence:**
  - `HALO2_PORT_VERTEX_CODE=check`: **2,900,000** Cairo Station 2P Co-op blocks (~46.4M vertices) + **2,800,000** 4P Coagulation blocks (~44.8M vertices) verified **0 mismatches, 0 fallbacks**.
  - Warm-cache interleaved A-B-A-B on Cairo Station 2P Co-op: `vtx` **`5.14 → 4.77 ms` (`-7.3%`)**; `sample` showed `h2_step_generic` dropped **-68.4%** (`155 → 49`), `h2_rows_run_short` **-61%** (`54 → 21`), and `_platform_memmove` dropped out of top self-time.
  - Live Mac Catalyst 4P Coagulation on final package: `30.01 FPS`, `1.94 ms` rec, `3.41 ms` vtx, `8.97 MB` live stereo PCM (`rms=1306.4`, `peak=26537`), flat `1` kqueue FD across 47.2s.
  - Live dual-Simulator verification on fresh Loop 4+5 `HaloPad.app`: **iPad Pro 13-inch (M5)** (`30 FPS` Title -> Campaign Options -> `0.9%` BG CPU -> clean resume) & **iPhone 17 Pro** (Halo 2 card -> Title -> `0.8%` BG CPU -> clean resume).
  - Final gate: `test_halo2_*.py` **22/22 PASS**, `test_xbox_*.py` **494/494 PASS**, `scripts/check-repo-safety.sh` **PASS**, `ref/halo2-decompiled` **CLEAN**, `generated/final-mac/HaloPad-mac.zip` (33 MiB) & `generated/final-ios/HaloPad.ipa` (35 MiB) strict codesign OK, `0` Homebrew deps, `0` JIT/`execv` symbols.


## 2026-12-30 — Loop 6 Direct-Threaded NEON Dispatch & Register-Register Lighting Dot Products (S1–S2)
- **Changes (`port/halo2/h2_no_vertex_jit.c`, `tests/test_halo2_no_jit.py`):**
  1. Replaced `switch (s->op)` with compile-time-specialized direct-threaded computed-goto runners (`H2_DEFINE_RUNNER` generating `h2_rows_run_4`, `h2_rows_run_1`, and `h2_rows_run_short` with dedicated per-opcode indirect branch sites for Apple Silicon branch prediction).
  2. Added `H2_OP_END` sentinel (eliminating loop bounds check and stride multiply) and compile-time expanded `H2_OP_POS_IN` / `H2_OP_POS_OUT` opcodes (eliminating `s->position`/`s->position_back` checks on >95% of shader steps).
  3. Added zero-spill `H2_OP_DOT3_REG` and `H2_OP_DOT4_REG` opcodes for register-register lighting dot products (`N·L`, `N·H`, `V·R`).
- **Verification & Evidence (`docs/artifacts/2026-12-30/halo2-loop6/`):**
  - `HALO2_PORT_VERTEX_CODE=check` across 3 heavy multi-viewport workloads: **9,100,000 blocks (~145.6M vertices), 0 mismatches, 0 fallbacks** (`check_cairo_2p`: 2.6M, `check_coag_4p`: 3.1M, `check_waterworks_4p`: 3.4M).
  - Warm-cache interleaved A-B-A-B on Cairo Station 2P Co-op: Loop 5 `vtx=3.48ms` (`12,765` tris), `cpu=12.18ms` → Loop 6 `vtx=3.47ms` (`13,004` tris, **-2.2%** per triangle), `cpu=12.09ms` (**-0.7%**), `30.00 FPS`; `sample` profile showed `h2_step_generic` dropped **-30.6%** (`49 → 34` samples).
  - Unit tests & safety: `test_halo2_*.py` **23/23 PASS**, `test_xbox_*.py` **494/494 PASS**, `scripts/check-repo-safety.sh` **PASS**.


## 2026-12-30 — Loop 7 Host-Only Global Elision, Dual-Issue Plan Splitting & Zero-Spill Skinning MAD/MUL (T1–T3)
- **Changes (`port/halo2/pass/h2_host_bias.cpp`, `port/halo2/h2_no_vertex_jit.c`, `port/ios/HaloPadHalo2.m`, `tests/test_halo2_no_jit.py`):**
  1. `port/halo2/pass/h2_host_bias.cpp`: Added module-level fixed-point `find_host_only_globals()` plus `PHI`/`Select` host-root propagation (`is_host_or_null_rec`) and libc allocator recognition (`malloc`/`calloc`/`realloc`/`strdup`/`aligned_alloc`/`mmap`). Cut `lsr #32` host-bias checks in `port__graphics__graphics_triangles_named.o` by **-72.5%** (`200 → 55`, shrinking `_port_assemble_named` by `-591` instructions / `-12.9%`) and in `port__graphics__graphics_vulkan.o` (`453 → 374`).
  2. `port/halo2/h2_no_vertex_jit.c`: Added hazard-checked dual-issue non-indexed plan splitting (`h2_try_split_dual_issue`), commutative `a_unswizzled` routing into `H2_OP_DOT{4,3}_IDX_B`, and a compact zero-spill `vmulq_laneq_f32` fast path (`H2_LANE_COMP`) for unswizzled bone-skinning `MAD`/`MUL` inside `h2_step_indexed_fast`.
  3. `port/ios/HaloPadHalo2.m`: Added `[self rebuildEngineMenu]` in `overlayDisplayChanged:` so the `Fill Screen` checkmark stays synchronized when toggled from Display Settings.
- **Verification & Evidence (`docs/artifacts/2026-12-30/halo2-loop7/`):**
  - `HALO2_PORT_VERTEX_CODE=check` across 3 heavy multi-viewport workloads: **9,400,000 blocks (~150.4M vertices), 0 mismatches, 0 fallbacks** (`check_cairo_2p`: 2.6M, `check_coag_4p`: 3.4M, `check_waterworks_4p`: 3.4M).
  - 8-second `sample` CPU profile on Cairo Station 2P Co-op: `h2_step_generic` dropped **`34 → <5` samples** (eliminated from top profile!), `h2_step_indexed_fast` dropped **`65 → 48` (-26.2%)**, `port_assemble_named` dropped **`100 → 90` (-10.0%)**, `port_vk_draw_done` dropped **`33 → 27` (-18.2%)**, total vertex engine samples dropped **`335 → 300` (-10.4%)**; warm-cache median `vtx` **`3.15 → 3.13 ms`** (`L7_B1` `2.67 ms`) at `30.00 FPS`.
  - Unit tests & safety: `test_halo2_*.py` **24/24 PASS**, `test_xbox_*.py` **494/494 PASS**, `scripts/check-repo-safety.sh` **PASS**.


## 2026-12-30 — Loop 8 Native Guest String Wrappers, Fallthrough `x27` Reuse & Full End-to-End Multi-Platform Regression (U1–U6)
- **Changes (`port/halo2/h2_runtime.s`, `scripts/halo2/translate.py`, `tests/test_halo2_no_jit.py`):**
  1. Added native Apple Silicon wrappers `_h2_guest_strlen`, `_h2_guest_strcpy`, `_h2_guest_strncpy`, `_h2_guest_strcmp`, `_h2_guest_strncmp`, and `_h2_guest_strchr` in `port/halo2/h2_runtime.s` and routed them in `scripts/halo2/translate.py` (**341** imports, `0` missing stubs).
  2. Preserved `x27` base caching across conditional-branch fallthrough (`b.*`, `cbz`/`cbnz`, `tbz`/`tbnz`) and `ccmp`/`ccmn` in `scripts/halo2/translate.py` (**11,075** redundant `add x27` elided across 1,131,107 guest instructions, `+825` over Loop 5).
- **Verification & Evidence (`docs/artifacts/2026-12-30/halo2-loop8/`):**
  - Rebuilt all 3 Apple SDKs (`maccatalyst`, `iphonesimulator`, `iphoneos`, `13 MiB` each) and packaged `generated/final-mac/HaloPad-mac.zip` (33 MiB), `generated/final-ios/HaloPad.ipa` (35 MiB), and `generated/final-sim/ios-app-arm64-apple-ios17.4-simulator/HaloPad.app`.
  - Package audit: Mac `codesign --verify --deep --strict` **PASS**; `otool -L` **0 `/opt/homebrew` deps** across all binaries & frameworks; `0` JIT/`execv`/`PROT_EXEC` symbols (`h2_apple_memory.c` uses `mprotect` solely for `PROT_READ` on read-only data).
  - Live Mac Catalyst regression:
    - Bink `intro_60.bik` + WMA music: `3,043,200` bytes stereo PCM, `rms=1199.4`, `peak=11109`, **`0` underruns**.
    - 100% Keyboard & Mouse 3D gameplay: **`30.01 FPS`**, `11.88 ms` CPU, `3.57 ms` vtx, mouse aim + SMG fire + grenade throw visually confirmed (`2_kbm_before.png` → `2_kbm_after.png`).
    - 2-Instance System Link LAN Host + Client: both joined and played the same live Slayer match (`3_syslink_host.png`, `3_syslink_client.png`).
    - 6-Level uninterrupted 160s soak (`Lockout → Zanzibar → Coagulation → Headlong → Waterworks → Foundation`): `crashed=False`, `levels_began=11`, **`kqueue_fds=[1, 1, 1, 1, 1, 1, 1, 1]`**, steady RSS `610.0 MiB`.
  - Live Dual-Simulator verification (T3 Code `device_open` + bound `agent-device` + `device_screenshot`):
    - **iPad Pro 13-inch (M5):** live 16:9 Widescreen Halo 2 (`ipad_l8_3d_title.png`), saved `Halo0001` profile, `1.6%` BG CPU, clean resume.
    - **iPhone 17 Pro:** live 16:9 Widescreen Halo 2 (`iphone_l8_3d_title.png`), saved `Halo0001` profile, `1.2%` BG CPU, clean resume.
  - Unit tests & safety: `test_halo2_*.py` **24/24 PASS**, `test_xbox_*.py` **494/494 PASS (0 skipped)**, `scripts/check-repo-safety.sh` **PASS**, `ref/halo2-decompiled` **CLEAN**.


## 2026-12-30 — Loop 9 Sub-Pixel Touch Aiming, Fast NEON Vertex Stores & Synchronized A/V Gameplay Capture (V1–V4)
- **Changes (`port/halo2/h2_apple_window.m`, `port/halo2/h2_apple_audio.c`, `port/halo2/h2_no_vertex_jit.c`, `tests/test_halo2_no_jit.py`):**
  1. `port/halo2/h2_apple_window.m`: Added fractional sub-pixel touch-aim accumulator (`g_look_acc_x`, `g_look_acc_y`) inside `h2_ios_add_look()` (cleared on `h2_ios_clear_touch_state()`) so fine touch-drag aiming on 120 Hz ProMotion iPads/iPhones never rounds fractional deltas to zero; added optional zero-overhead timestamped BGRA8 frame capture (`H2_VIDEO_CAPTURE`, `CLOCK_MONOTONIC`).
  2. `port/halo2/h2_apple_audio.c`: Logged `[HaloPad-H2] AUDIO_CAPTURE_START ns=<CLOCK_MONOTONIC_NS> rate=48000 ch=2` when `H2_AUDIO_CAPTURE` writes its first PCM block for millisecond-accurate A/V lip sync.
  3. `port/halo2/h2_no_vertex_jit.c`: Hoisted `d1 == NULL` out of inner `L_DOT4_CONST_B`/`L_DOT3_CONST_B`/`L_DPH_CONST_B` loops, added direct `dst_row0` single-component store fast path for `H2_OP_DOT3_REG`/`H2_OP_DOT4_REG`, and added `omask == 0` fast store path in `h2_store_row()`.
  4. `tests/test_halo2_no_jit.py`: Added `test_loop9_touch_subpixel_accumulator_av_capture_and_neon_fast_stores`.
- **Verification & Evidence:**
  - `HALO2_PORT_VERTEX_CODE=check` in live 3D Outskirts: **4,800,000 blocks (~76.8M vertices) verified bit-exact (`0` mismatches)**.
  - Rebuilt all 3 Apple SDKs (`maccatalyst`, `iphonesimulator`, `iphoneos`, `332/332` imports, `13 MiB` each) and packaged `generated/final-mac/HaloPad-mac.zip` (33 MiB), `generated/final-ios/HaloPad.ipa` (35 MiB), and `generated/final-sim/ios-app-arm64-apple-ios17.4-simulator/HaloPad.app` (`codesign --verify --deep --strict` PASS, `0` `/opt/homebrew` deps).
  - Recorded and visually verified 52s 16:9 30 FPS **Metropolis ("Ladies Like Armor-Plating")** Campaign gameplay with real synchronized 48 kHz stereo Halo 2 audio (`docs/artifacts/2026-12-30/halo2-demo/halopad-halo2-gameplay-with-audio.mp4`, 24 MB, `1280×720` H.264 + 48 kHz Stereo AAC `192k`, `17 ms` A/V drift across 103.7s, `mean_volume: -19.4 dB`, `max_volume: -0.4 dB`, `0` underruns).
  - Verified live Loop 9 `HaloPad.app` on **iPad Pro 13-inch (M5) Simulator** (`device_open` + bound `agent-device` + `device_screenshot`): live 3D Halo 2 title + precision touch pan + `1.3%` BG CPU parking.
  - Unit tests & safety: `test_halo2_*.py` **25/25 PASS**, `test_xbox_*.py` **494/494 PASS (0 skipped)**, `scripts/check-repo-safety.sh` **PASS**, `ref/halo2-decompiled` **CLEAN**.
  - **Next (Loop 10):** Replace unused upstream `port__link__ask_player.o` (`posix_spawnp` CLI dialog helper) with a zero-spawn stub on Apple builds so `HaloPad.ipa` has zero `posix_spawn` symbols.


## 2026-12-30 — Loop 10 Release Readiness, Zero `posix_spawn`, Pinned MoltenVK, CI/PadMint Parity & Full Docs Integration (W1–W5)
- **Changes:**
  1. `scripts/halo2/build-apple.py` + `port/halo2/h2_apple_compat.c`: Excluded unused upstream CLI dialog helper `port/link/ask_player.c` (`posix_spawnp`) and replaced it with zero-spawn Apple stubs (`port_bare_name`, `port_ask_for_copy`, `port_ask_to_copy`, `port_progress_*`). All 3 SDK `libhalopad-halo2.a` archives now have **0 `posix_spawn`/`execv`/`fork`/JIT symbols** (`175` objects, `332/332` imports).
  2. `scripts/build-ios-app.py`: Preferred pinned `generated/halo2-moltenvk/MoltenVK/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib` and `generated/halo2-moltenvk/MoltenVK/LICENSE` for Mac Catalyst builds so GitHub Actions and fresh Macs build cleanly without `brew install molten-vk`.
  3. `scripts/xbox/candidate.py` + `scripts/builder/build.sh` + `scripts/check-repo-safety.py`: Updated `candidate.audit()` to accept and SHA-256/no-JIT verify optional `data/halo2/{build.json,halo2_guest.elf}` and Halo 2 license notices alongside OpenCE; guarded `HALO2=auto` in `build.sh` when `scripts/halo2/build-apple.py` is absent in isolated fixture tests; added `.xiso` and `.bik` to `check-repo-safety.py`.
  4. `.github/workflows/{halopad-build.yml,halopad-player-build.yml}` + `padmint.json`: Added `llvm@22` and `lld@22` so GitHub Actions player/release builds and PadMint build Halo 2 automatically alongside OpenCE.
  5. Documentation parity: Updated `README.md`, `docs/PLAYER_GUIDE.md`, `docs/BUILDING.md`, `docs/CREDITS.md`, `docs/CHANGELOG.md`, `docs/STATUS.md`, and `docs/HALO2-RELEASE-NOTES-DRAFT.md` to cover all three editions consistently.
  6. `tests/test_halo2_no_jit.py`: Added `test_loop10_zero_posix_spawn_and_candidate_audit_halo2_support`.
- **Verification & Evidence:**
  - Full `scripts/builder/build.sh --xbox-only --mac` & `--xbox-only` (`0.3.18/1`) produced `HaloPad-mac.zip` (36.8 MB) and `HaloPad.ipa` (36.9 MB): **`candidate.audit()` PASS** on both with `require_notices=True`, strict `codesign` PASS, `0` `/opt/homebrew` deps, live pinned-MoltenVK Mac Catalyst Vulkan + CoreAudio boot PASS.
  - Tests & release gates: `prepare_release.py --version 0.3.18` PASS, `test_halo2_*.py` **26/26 PASS**, `test_xbox_*.py` **494/494 OK**, `test_builder_updates.py` **23/23 PASS**, all remaining core test suites PASS, full commit history scan (`0` forbidden hits), `scripts/check-repo-safety.sh` **PASS**, `ref/halo2-decompiled` **CLEAN**.
  - Merged `codex/halopad-halo2` into `main` and pushed to `origin` per Chris's explicit instruction.
