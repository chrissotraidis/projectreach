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
