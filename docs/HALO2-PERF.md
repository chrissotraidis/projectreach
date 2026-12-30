# HaloPad + Halo 2 Performance Optimization Report (P2)

Measured on Apple M2 (Mac Catalyst sandboxed `HaloPad.app`, retail Halo 2 disc, Armory `01a_tutorial.map`, 300 heavy 3D frames, `HALO2_PORT_GRAPHICS_TIMES`).

## Optimizations Applied

1. **Fast-path host indirect calls (`port/halo2/pass/h2_host_bias.cpp`):**
   - Split `rewrite_indirect_call` into a predicted-hot host branch (`MD_prof` weight 1000:1) and a cold guest branch. Host function pointers (thousands of Vulkan `vkCmd*`, FFmpeg, and CoreAudio calls per frame) execute directly with zero `_h2_dispatch_lookup(0)` call and zero `x28` inline-asm save/restore barriers.
2. **Triple-buffered `MTLStorageModeShared` presentation ring (`port/halo2/h2_apple_window.m`):**
   - Replaced single `MTLTexture` with a 3-slot `MTLStorageModeShared` ring (`H2_TEX_RING = 3`), set `maximumDrawableCount = 3` and `displaySyncEnabled = NO` (Mac Catalyst) so Halo 2's own Xbox frame pacing never stalls on redundant layer vsync or GPU/CPU texture hazards.
3. **Host `-O3` & P-core QoS (`scripts/halo2/build-apple.py`, `port/halo2/h2_apple_window.m`):**
   - Compiled all 176 Apple host objects at `-O3` (preserving `-ffp-contract=off -fno-strict-aliasing -fwrapv` for bit-exact FP) without DWARF bloat, shrinking `libhalopad-halo2.a` from **21 MiB → 13 MiB (-38%)**.
   - Pinned the Halo 2 game thread to `QOS_CLASS_USER_INTERACTIVE` so Apple Silicon schedules it on Performance cores.
4. **Evaluated and rejected `HALO2_PORT_SECOND_THREAD=1`:**
   - Measured worse on Apple Silicon M2 (mean 23.9 FPS, p95 76.5 ms vs 30.0 FPS / 33.9 ms single-threaded) due to cross-core contention. Kept `HALO2_PORT_SECOND_THREAD=0`.

## Measured Before vs. After (Heavy 3D Armory Frames, n = 300)

| Metric | Baseline (`clean_base`) | Optimized (`opt_cool`) | Improvement |
| --- | ---: | ---: | ---: |
| **Frame Rate (median / mean)** | 30.0 / 29.9 FPS | **30.0 / 30.0 FPS** | Locked 30 FPS |
| **Total CPU / frame (median)** | 16.48 ms | **13.17 ms** | **-20.1%** |
| **Total CPU / frame (p95)** | 24.77 ms | **14.99 ms** | **-39.5%** |
| **Vulkan draw recording (`record`)** | 2.63 ms | **1.69 ms** | **-35.7%** |
| **Metal present (`present`, med / p95)** | 0.43 ms / 0.88 ms | **0.30 ms / 0.45–0.75 ms** | **-30.2% med / up to -48.9% p95** |
| **Vertex interpreter (`vertex`)** | 8.19 ms | **6.76 ms** | **-17.5%** |
| **Game AOT CPU (`game`)** | 2.43 ms | **1.75 ms** | **-28.0%** |
| **Archive size (`libhalopad-halo2.a`)** | 21 MiB | **13 MiB** | **-38.1%** |
| **`HALO2_PORT_GRAPHICS_CHECK=1`** | 0 differing pixels | **0 differing pixels** | Byte-for-byte exact |

Raw CSVs & logs: `docs/artifacts/2026-12-29/halo2-polish/P2/{clean_base,second_thread,opt_cool,opt_light}_times.txt` and `opt_check.log`.

---

## Round-2 Profiling & Optimization (`D2`)

An 8-second 1 ms macOS `sample` profile on live 3D gameplay (`docs/artifacts/2026-12-29/halo2-deep/D2/sample_armory.txt`) identified `port_rows_loops` as **46% of all active HaloPad CPU (`863` samples)**, followed by `h2_text` (`163`), `port_assemble_named` (`139`), and `port_program_run_rows` (`124`). Disassembly revealed two structural bottlenecks:
- Every `fmul`/`fadd` in `port_rows_loops` emitted 1–2 NEON-to-GPR NaN reductions (`fcmeq + mvn + umaxv + fmov + tbnz`, plus a redundant `fcmeq + bic + addv + fmov + cbnz` in `port_row_mul`), stalling the Apple Silicon FP-to-GPR bridge up to **44 times per DOT4 step**.
- `port/halo2/pass/h2_host_bias.cpp` did not recognize `ConstantExpr` GEPs rooted at host `GlobalValue`s (`port_row_shape`, `port_program_blocks`), emitting dynamic-base range checks (`orr + lsr + cmp + csel`) on host globals and eagerly loading `h2_guest_base` in pure-host functions.

### Round-2 Changes Applied

1. **Zero-JIT Bit-Exact Batched-NaN NEON Vertex Evaluator (`port/halo2/h2_no_vertex_jit.c`):**
   - Replaced the stub with a 100% AOT-compiled ARM64 NEON row evaluator (`-O3 -mcpu=apple-a12 -ffp-contract=off`, no `h2_host_bias`, zero `PROT_EXEC`, zero JIT).
   - Unrolls all 4 vertex groups (16 vertices) across NEON pipes with zero per-op FP-to-GPR stalls, accumulating a single NEON `nan_ok = vandq_u32(nan_ok, vceqq_f32(r, r))` mask across the block and returning `0` on any NaN so `graphics_program_rows.c` transparently reruns that block through exact `port_rows_loops`.
   - Removed the stale `setenv("HALO2_PORT_VERTEX_CODE", "0", 1)` override in `port/halo2/h2_apple_window.m` so the AOT NEON evaluator runs by default while honoring `HALO2_PORT_VERTEX_CODE=check` and `HALO2_PORT_VERTEX_CODE=0`.
2. **Host-Global GEP Elision & Lazy `h2_guest_base` (`port/halo2/pass/h2_host_bias.cpp`):**
   - Added `is_known_host_root()` covering `GlobalValue`, `AllocaInst`, and `GEP`/`BitCast` chains (`ConstantExpr` or instruction) rooted at them, avoiding unnecessary GEP cloning and dynamic-base range checks on host memory.
   - Loaded `h2_guest_base` lazily so pure-host functions avoid reserving a register for it.
3. **Apple Silicon Codegen Target (`scripts/halo2/build-apple.py`):**
   - Added `-mcpu=apple-a12` (minimum CPU for iOS 17.4+ and all Apple Silicon Macs) to host C and Objective-C builds.

### Round-2 Measured Results (Heavy 3D ~43k-Triangle Scene, Apple M2)

| Metric | Pre-D2 (P2 baseline, 42.9k tris) | D2 (`h2_host_bias` + `-mcpu=apple-a12`, `VERTEX_CODE=0`) | D2 Full (Batched-NaN NEON, `VERTEX_CODE=1`) | Total D2 Improvement |
| --- | ---: | ---: | ---: | ---: |
| **Frame Rate (median / mean)** | 30.00 / 30.00 FPS | 30.00 / 30.01 FPS | **30.02 / 30.01 FPS** | Locked 30 FPS |
| **Vertex stage (`vertex`, med)** | 8.78 ms | 6.90 ms | **4.94 ms** | **-43.7%** |
| **Total CPU / frame (`cpu`, med)** | 16.52 ms | 13.06 ms | **11.94 ms** | **-27.7%** |
| **Idle frame headroom (`pace`, med)** | 16.71 ms | 20.31 ms | **21.57 ms** | **+4.86 ms (+29.1%)** |
| **Vulkan `record` (med)** | 3.27 ms | 2.72 ms | **2.89 ms** | **-11.6%** |
| **Metal `present` (med)** | 0.34 ms | 0.23 ms | **0.29 ms** | **-14.7%** |
| **`HALO2_PORT_VERTEX_CODE=check`** | — | — | **700,000+ blocks (>11M vertices), 0 mismatches, 0 fallbacks** | **100% bit-exact** |
| **`HALO2_PORT_GRAPHICS_CHECK=1`** | 0 differing pixels | — | **0 differing pixels byte-for-byte** | **100% pixel-exact** |

Raw artifacts: `docs/artifacts/2026-12-29/halo2-deep/D2/{sample_armory,sample_armory_d2_after}.txt`, `d2_armory_check.log`, `d2_ab_{before,after_clean}.txt`.

---

## Round-3 Evaluation & Full-Disc 27-Map Performance Matrix (`M2`–`M5`)

### Round-3 Vertex Experiment (`M2`, Evaluated & Reverted)
- Tested removing the stack `vector[4]` bounce for `MOVE`/`MUL`/`ADD`/`MAD` inside `port/halo2/h2_no_vertex_jit.c`.
- Verified **3,200,000+ vertex blocks (>51M vertices)** 100% bit-exact (`0` mismatches), but measured a `+0.95 ms` regression (`5.89 ms` vs `4.94 ms`) from switch icache/stack-frame expansion. Reverted cleanly to the faster D2 evaluator.
- Additionally verified **3,500,000+ late-game vertex blocks (>56M vertices)** on **The Arbiter** (`04a_gasgiant`, `1.9M` blocks, `0` mismatches, `108` real NaN fallbacks handled seamlessly) and **Gravemind** (`07a_highcharity`, `1.6M` blocks, `0` mismatches).

### Full Retail Disc Sweep (Apple M2, Mac Catalyst Sandboxed `HaloPad.app`, All 27 Playable Maps)

Every shipping Campaign mission (15/15), Multiplayer map (12/12, including unlocked Foundation), and 4-Player Split-Screen stress match runs locked at **30 FPS** with **>62% CPU frame-budget headroom** (`cpu <= 12.65 ms` out of `33.33 ms`):

| Mode / Map | FPS (med) | CPU (med) | Vertex (med) | Triangles (med) |
| --- | ---: | ---: | ---: | ---: |
| Campaign — `00a_introduction` / `01a_tutorial` (The Armory, heavy 43k scene) | 30.02 | 11.94 ms | 4.94 ms | 42,900 |
| Campaign — `01b_spacestation` (Cairo Station, solo) | 30.00 | 12.21 ms | 3.75 ms | — |
| Campaign — `03a_oldmombasa` (Outskirts) | 30.00 | 12.65 ms | 4.67 ms | 17,030 |
| Campaign — `03b_newmombasa` (Metropolis) | 30.01 | 12.57 ms | 5.07 ms | 20,436 |
| Campaign — `04a_gasgiant` (The Arbiter) | 30.00 | 12.23 ms | 4.24 ms | 14,228 |
| Campaign — `04b_floodlab` (The Oracle) | 29.97 | 8.30 ms | 1.83 ms | 4,611 |
| Campaign — `05a_deltaapproach` (Delta Halo) | 29.99 | 12.33 ms | 3.59 ms | 10,820 |
| Campaign — `05b_deltatowers` (Regret) | 30.00 | 11.79 ms | 3.52 ms | 8,621 |
| Campaign — `06a_sentinelwalls` (Sacred Icon) | 29.99 | 9.63 ms | 2.03 ms | 5,892 |
| Campaign — `06b_floodzone` (Quarantine Zone) | 30.01 | 11.33 ms | 3.65 ms | 12,752 |
| Campaign — `07a_highcharity` (Gravemind) | 30.00 | 11.70 ms | 3.86 ms | 11,564 |
| Campaign — `08a_deltacliffs` (Uprising) | 30.00 | 10.08 ms | 3.04 ms | 16,536 |
| Campaign — `07b_forerunnership` (High Charity) | 30.00 | 8.90 ms | 3.10 ms | 18,522 |
| Campaign — `08b_deltacontrol` (The Great Journey) | 30.00 | 10.31 ms | 3.79 ms | 25,002 |
| Multiplayer — Lockout / Ascension / Midship / Ivory Tower | 29.98–30.01 | 7.67–12.05 ms | 2.52–4.32 ms | 7.2k–12.1k |
| Multiplayer — Beaver Creek / Burial Mounds / Colossus / Zanzibar | 29.99–30.01 | 6.29–12.64 ms | 1.66–4.43 ms | 5.7k–22.7k |
| Multiplayer — Coagulation / Headlong / Waterworks / Foundation | 30.00–30.01 | 5.47–12.07 ms | 1.60–3.93 ms | 6.9k–13.9k |
| **4-Player Split-Screen** — Lockout (4 simultaneous viewports) | **30.00** | **11.23 ms** | **3.28 ms** | **16,176** |
| **4-Player Split-Screen** — Coagulation (4 simultaneous viewports) | **30.00** | **12.27 ms** | **4.01 ms** | **26,733** |
| **System Link LAN** — Hosted match (sandboxed Catalyst) | **29.99** | **5.67 ms** | — | — |

## Round 3 (Loop 2 / N5): Cached-Plan, Register-Resident Zero-Spill NEON Vertex Evaluator

Real 8s 1ms macOS `sample` profiling on 4-Player Split-Screen Coagulation with full split-screen detail (`HALO2_PORT_SPLIT_SCREEN_DETAIL=1`) identified three avoidable bottlenecks inside `port/halo2/h2_no_vertex_jit.c`:
1. `port_row_code_find()` rebuilt `port_program_plan_rows()` on every shader switch (`45` samples).
2. Static constants (`s->constant == 1`) were splatted into `rows[PORT_ROW_CONSTANT]` (256 B/step) and immediately reloaded.
3. Elementwise ops wrote to a 512 B stack `vector[4]` array and copied back via `_platform_memmove` (`100` samples).

Replaced with a 2-way 128-slot pure-data plan cache (`h2_plan_cache`, verified by full shader-word `memcmp`), register-resident inline constants (`vmulq_laneq_f32` for `DOT4`/`DOT3`/`DPH` + register splats), and per-group alias-safe direct stores (`zero` JIT, `zero` `PROT_EXEC`, `-ffp-contract=off`):

| Workload (`HALO2_PORT_SPLIT_SCREEN_DETAIL=1`, n=240) | Before (D2 NEON) | After (N5 Cached-Plan NEON) | Improvement |
| --- | --- | --- | --- |
| **4P Split-Screen Coagulation — Vertex time** (`21.7k→22.7k tris`) | `6.36 ms` | **`5.16 ms`** | **`-18.9%`** (~54% faster than upstream loops) |
| **4P Split-Screen Coagulation — Total CPU frame time** | `12.89 ms` | **`11.08 ms`** | **`-14.0%`** (locked **30.01 FPS**, 67% headroom) |
| **Single-player 3D Ivory Tower (100% KBM + `MOUSE_AIM=1`)** | — | **`3.91 ms` CPU / `1.13 ms` vtx** | Locked **30.01 FPS** |

- **Bit-exact verification (`HALO2_PORT_VERTEX_CODE=check`):** `3,500,000` vertex blocks on 4P Coagulation + `8,500,000` vertex blocks on Campaign (`12,000,000` blocks ≈ **192,000,000 vertices**) — **`0` mismatches**.
- **Post-optimization `sample`:** `port_program_plan_rows` and `_platform_memmove` completely eliminated from active hotspots.

## Round 4 (Loop 3 / L1): Outlined L1-ICache-Resident 4-Group-Parallel NEON

ARM64 disassembly (`otool -tv`) showed inlining the cold `H2_OP_GENERIC` fallback + short-block path expanded `_port_row_code_run` to `9,390` instructions (`37.5 KiB`) and `461` stack stores. Outlining `h2_step_generic`, `h2_step_compare`, `h2_step_scalar_fast`, and `h2_rows_run_short` (`__attribute__((noinline))`) plus plan-time cross-component alias detection (`h2_has_cross_comp_alias`) for 4-group-parallel register ops (`H2_OP_MAD_REG`, `MUL_REG`, `ADD_REG`) with independent per-group `nan_ok[4]` masks:
- **Code size:** `9,390` → **`1,660` instructions (`5.7×` smaller, 6.6 KiB, 100% L1-icache resident)**
- **Stack stores:** `461` → **`24` (`-94.8%`)**
- **4P Split-Screen Coagulation (`SPLIT_SCREEN_DETAIL=1`, clean idle):** `vtx` **`5.16 → 4.16 ms` (`-19.4%`)**, locked **`30.00 FPS`** (`3,300,000` blocks ≈ 52.8M vertices verified `0` mismatches via `HALO2_PORT_VERTEX_CODE=check`).
- **Additional Loop-3 Workloads (all locked 30 FPS with `SPLIT_SCREEN_DETAIL=1`):**
  - 2-Player Side-by-Side Co-op Campaign (Cairo Station Legendary): **`29.99 FPS`**, `12.50 ms` CPU, `4.78 ms` vtx
  - 4-Player Capture the Flag (Coagulation, `34,992` tris): **`30.00 FPS`**, `16.55 ms` CPU, `5.72 ms` vtx
  - 4-Player Oddball (Lockout, `17,936` tris): **`30.00 FPS`**, `12.12 ms` CPU, `3.69 ms` vtx
