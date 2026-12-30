# HaloPad + Halo 2 iOS Memory & No-JIT Execution Design (H9)

Status: **PASS — Verified with zero JIT and zero `PROT_EXEC` across all 3 Apple SDKs (`maccatalyst`, `iphonesimulator`, `iphoneos`) and live retail-disc boot through Main Menu and Campaign Level 1 on both iPad Pro 13-inch (M5) and iPhone 17 Pro Simulators.**

## Why Upstream's Mac Loader Cannot Run on iOS

Inspection of `ref/halo2-decompiled/port/macos/` identified **four** blockers for iOS (and hardened/sandboxed Mac Catalyst):

1. **Runtime code loading (`port/macos/loader/loader.c:127-160`):** Reads `game.elf` from disk into memory and calls `mprotect(..., PROT_EXEC)` + `sys_icache_invalidate`. iOS forbids unsigned executable pages.
2. **Runtime vertex-program JIT (`port/macos/graphics/vertex_pages.h:9-24`):** Allocates anonymous `PROT_READ | PROT_WRITE` pages, emits ARM64 machine code for Xbox vertex programs, and flips them to `PROT_READ | PROT_EXEC`. Disallowed on iOS without JIT entitlements.
3. **Hardcoded 1 TiB guest address (`port/macos/pass/guest_bias.h:3`):** Assumes `GUEST_BIAS = 0x10000000000ULL` (1 TiB), which exceeds the user virtual address ceiling on several iPhone models even with `extended-virtual-addressing`.
4. **Mach-O mirroring + ASLR `execv` retry (`port/macos/host/window.c:53-109`):** Uses `mach_vm_remap` to mirror the host Mach-O binary into `GUEST_BIAS | low32` (needed for 7 DirectSound COM vtable methods in `port/sound/decoder.c` and `stream.c`) and calls `execv()` up to 16 times if ASLR places the binary outside `[0x100000, SHARED_AT)`. iOS forbids both `execv` and executable remapping.

## HaloPad's Single-Process, Zero-JIT Solution (Mac Catalyst + iOS)

HaloPad uses the **same AOT base-register architecture** proven in OpenCE (`scripts/xbox/translate.py`, `port/xbox/xg_memory.c`):

1. **Dynamic 4 GiB-aligned reservation (`port/halo2/h2_apple_memory.c`):**
   - Reserves one 4 GiB-aligned window via `vm_map(mach_task_self(), &reservation, 0x100000000ULL, 0xFFFFFFFFULL, VM_FLAGS_ANYWHERE, ..., VM_PROT_NONE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE)` — identical to `port/xbox/xg_memory.c`.
   - Stores the runtime base in `uint64_t h2_guest_base` and pins it in callee-saved register **`x28`** throughout guest execution.
   - Maps `SHARED_AT` (`0x1f000000`), console physical RAM (`0x80000000`, 64 MiB RW), its twin view (`0xf0000000` -> `0x80000000` via `mach_vm_remap` on RW data memory only), and the guest stack (`0x70000000`). **No page in the window is ever marked `PROT_EXEC`.**
2. **AOT guest translation (`port/halo2/pass/h2_reserve_pass.cpp` + `scripts/halo2/translate.py`):**
   - Compiles Halo 2's arm64-32 objects unbiased with `+reserve-x18,+reserve-x27,+reserve-x28` and `no-jump-tables=true`, lowering `memcpy`/`memmove`/`memset` to `port/halo2/h2_memory.s`.
   - `scripts/halo2/translate.py` translates every instruction of `halo2_guest.elf`'s executable sections into ordinary Apple Mach-O ARM64 assembly (`h2_guest.s`) linked into `libhalopad-halo2.a` (Apple-signed `__TEXT,__text`):
     - General-register loads/stores become `add x27, x28, wN, uxtw` + `[x27, ...]`.
     - Stack accesses (`sp`) remain untouched (host pointer inside `h2_guest_base`).
     - `adrp`/`adr` become 32-bit guest constants (`movz`/`movk`).
     - Direct calls to host stubs become direct branches to Apple host symbols.
     - Indirect branches (`blr`/`br`) go through `_h2_dispatch` (`port/halo2/h2_runtime.s`) using a zero-relocation 32-bit offset table (`_h2_table`) inside `__TEXT,__text`.
   - At runtime, `h2_load_guest_data()` copies only non-executable data segments (`PROT_READ` or `PROT_READ | PROT_WRITE`, **zero `PROT_EXEC`**) from `data/halo2/halo2_guest.elf` into `h2_guest_base`.
3. **Eliminating `mirror()` and `execv()` (`port/halo2/pass/h2_host_bias.cpp` + `port/halo2/h2_game_calls.h`):**
   - `h2_host_bias.cpp` dynamically loads `h2_guest_base` (no hardcoded 1 TiB constant), defers constructors to `__DATA,h2_first` / `__DATA,h2_ctors` (only run when Halo 2 is launched), and routes host->guest indirect callbacks (`< 4 GiB`) through `_h2_dispatch_lookup` while preserving caller `x28`.
   - `h2_game_calls.h` replaces upstream `PORT_MAC_SLOT` with synthetic 32-bit callback IDs (`0x1e000000 + idx * 4`) registered in `h2_host_callbacks[]` and dispatched by `_h2_dispatch`, removing the only dependency on Mach-O binary mirroring.
4. **Eliminating runtime vertex-program JIT (`port/halo2/h2_no_vertex_jit.c`):**
   - Replaces `port/graphics/graphics_program_code.c` at build time so `vertex_pages.h`, `vertex_code_arm64.h`, and `mprotect(..., PROT_EXEC)` are **not even compiled** into `libhalopad-halo2.a`.
   - Implements a 100% AOT-compiled, zero-JIT, bit-exact batched-NaN ARM64 NEON vertex row evaluator (`-O3 -mcpu=apple-a12 -ffp-contract=off`, zero `PROT_EXEC`, zero `h2_guest_base` bias overhead) that falls back transparently to `port_rows_loops` on any NaN and still respects `HALO2_PORT_VERTEX_CODE=0` or `HALO2_PORT_VERTEX_CODE=check` (verified 0 mismatches across millions of vertices).

## Verification Checklist (H9 Gate)

- [x] Static inspection (`tests/test_halo2_no_jit.py` + `nm -A -u ref/halo2-build/out/{maccatalyst,iphonesimulator,iphoneos}/libhalopad-halo2.a`):
  - **13 MiB** static archive (`1,131,107` translated guest instructions, **332/332** host imports bound, `0` missing stubs, `0` undefined `sys_icache_invalidate`, `0` `execv`/`execve`/`fork`), built cleanly for `maccatalyst`, `iphonesimulator`, and `iphoneos`.
  - Only `mprotect` symbol reference across all 176 host objects + translated guest is `h2_apple_memory.o` (`port/halo2/h2_apple_memory.c`), which sets `.rodata` ELF data segments and copied host constant sections strictly `PROT_READ` (zero `PROT_EXEC` anywhere).
  - Neither `code_memory.c` nor `vertex_pages.h` nor `sse_fixup.c` is linked.
- [x] Runtime log on sandboxed Mac Catalyst confirms:
  - `reserved 4 GiB guest window at 0x7000000000 (no PROT_EXEC, no JIT)`
  - `loaded 4 data-only segments (0 PROT_EXEC); entry=0x205400d0 ctors=0x20554000..0x205540e4`
  - `running 57 guest constructors` -> `entering Halo 2 port_low_main` -> live MoltenVK -> Metal Main Menu & Campaign play (`docs/artifacts/2026-12-29/halo2/{H5/mainmenu_halopad,H6/level1_halopad,H7/armory_gameplay}.png`).
- [x] Live retail-disc verification on **iPad Pro 13-inch (M5)** and **iPhone 17 Pro** Simulators (`HaloPad.app` with `MoltenVK.framework`):
  - `reserved 4 GiB guest window at 0x7000000000 (no PROT_EXEC, no JIT)`
  - `loaded 4 data-only segments (0 PROT_EXEC); entry=0x205400d0 ctors=0x20554000..0x205540e4`
  - `running 57 guest constructors` -> `entering Halo 2 port_low_main at guest 0x205400d0`
  - Navigated Title -> Profile -> Keyboard -> Don't Sign In -> **Halo 2 Main Menu** -> **Campaign Level 1** (`00a_introduction` + playable first-person `01a_tutorial` Armory) entirely via `HPOverlay` touch controls, tested `⋯` menu (`Controls`, `Display`, `Help`, `Switch Edition…`), and survived background (`home`) & return (`open`) on both Simulators (`docs/artifacts/2026-12-29/halo2/H9/ipad_mainmenu.png`, `H10/ipad_armory_playable.png`, `H10/iphone_mainmenu.png`, `H10/iphone_armory_playable.png`).
